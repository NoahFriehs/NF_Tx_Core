// TransactionManager: the mapped-CSV import (a profile of the user's says what the columns are).

#include "TransactionParser.h"
#include "RowSource.h"
#include "Util/Ids.h"
#include <set>
#include <algorithm>
#include <ctime>
#include "TransactionManager.h"
#include "FileLog.h"
#include "MappedCsv.h"
#include "ParseBudget.h"
#include <cmath>
#include <map>
#include <optional>

namespace {

//! One booked mapped row, with the next transaction id.
BaseTransaction mappedRow(const std::tm &date, const std::string &currency, long double amount, long double spent,
                          long double bonus, const std::string &kind, TransactionType type,
                          const std::string &description, const std::string &hash, const std::string &native) {
    TransactionStruct s;
    s.transactionId = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(s.transactionId + 1);
    s.transactionDate = date;
    s.currencyType = currency;
    s.amount = amount;
    s.nativeAmount = spent;
    s.amountBonus = bonus;
    s.transactionTypeString = kind;
    s.transactionType = type;
    s.description = description;
    s.transactionHash = hash;
    s.notes = native;
    s.source = RowSourceTag::kMapped;
    BaseTransaction tx;
    tx.fromTransactionStruct(s);
    return tx;
}

//! The stored mapped rows of [bucket] by key: a re-import refreshes a
//! matched row's tag (a profile's domestic switch), text and party in place.
using MappedIndex = std::map<TransactionManager::AppendKey, std::vector<size_t>>;

MappedIndex mappedIndexOf(const std::vector<BaseTransaction> &bucket, bool exportPrecision) {
    MappedIndex index;
    for (size_t i = 0; i < bucket.size(); ++i) {
        if (RowHash::isMapped(bucket[i].getTransactionHash())) {
            index[TransactionManager::appendKeyOf(bucket[i], exportPrecision)].push_back(i);
        }
    }
    return index;
}

//! The profile id in a mapped row's hash ("mp:<id>:KIND...").
std::string profileIdOf(const std::string &hash) {
    const size_t from = hash.find(':') + 1;
    return hash.substr(from, hash.find(':', from) - from);
}

//! The account a bank row's party names; "" = none.
std::string accountOf(const std::string &party) {
    for (size_t at = 0; at <= party.size();) {
        const size_t end = std::min(party.find('|', at), party.size());
        if (party.compare(at, 8, "account=") == 0) return party.substr(at + 8, end - at - 8);
        at = end + 1;
    }
    return "";
}

//! True when [stored] can be the same line of the same account as [fresh]: an
//! equal fee on one day at two banks is two rows. A profile made again keeps
//! its account by the number or, without one, by its name.
bool sameMappedAccount(const BaseTransaction &stored, const BaseTransaction &fresh, const std::string &profileName) {
    const std::string a = accountOf(stored.getParty()), b = accountOf(fresh.getParty());
    if (!a.empty() && !b.empty()) return a == b;
    if (profileIdOf(stored.getTransactionHash()) == profileIdOf(fresh.getTransactionHash())) return true;
    const std::string kind = stored.getTransactionTypeString();
    return kind == profileName || kind.rfind(profileName + " ", 0) == 0;
}

//! The coins exchanges price trades in. A list, not "anything but a fiat
//! code": a bank's odd currency text must not become a coin.
bool isQuoteCoin(const std::string &code) {
    static const std::set<std::string> coins{"USDT", "USDC", "BUSD", "FDUSD", "TUSD", "DAI", "EURC", "EURI", "EURT",
                                             "BTC", "XBT", "ETH", "BNB", "SOL", "XRP", "TRX"};
    return coins.count(code) > 0;
}

//! A trade priced in a coin is a swap: one coin in, the other out, no cash.
//! The fee is in the quote, like a Kraken coin pair's.
std::optional<BaseTransaction> mappedSwap(const MappedCsv::Row &row, const std::string &hash) {
    using MappedCsv::Kind;
    if ((row.kind != Kind::Buy && row.kind != Kind::Sell) || row.asset.empty() || row.quantity == 0.0 ||
        !isQuoteCoin(row.currency)) return std::nullopt;
    const bool buy = row.kind == Kind::Buy;
    const std::string quote = row.currency == "XBT" ? "BTC" : row.currency;
    const long double coins = std::fabs(row.quantity);
    const long double paid = std::fabs(row.cash);
    BaseTransaction tx = mappedRow(row.date, buy ? row.asset : quote, buy ? coins : paid - row.fee - row.tax, 0.0L, 0.0L,
                                   "Swap", STRING, row.description, hash, "EUR");
    TransactionStruct s = tx.getTransactionStruct();
    s.toCurrencyType = buy ? quote : row.asset;
    s.toAmount = buy ? paid + row.fee : coins;
    tx.fromTransactionStruct(s);
    tx.setParty(row.party);
    return tx;
}

//! The asset leg of a mapped row; nullopt for a kind without one.
std::optional<BaseTransaction> mappedAssetLeg(const MappedCsv::Row &row, const std::string &hash) {
    using MappedCsv::Kind;
    // The asset leg costs what the cash leg paid (a buy) or returned (a
    // sale), so a trade moves no money spent overall.
    BaseTransaction tx;
    switch (row.kind) {
        case Kind::Buy:
            tx = mappedRow(row.date, row.asset, row.quantity, std::fabs(row.cash) + row.fee, 0.0L,
                           "crypto_purchase", crypto_purchase, row.description, hash, row.currency);
            break;
        case Kind::Sell: {
            const long double proceeds = std::fabs(row.cash) - row.fee - row.tax;
            tx = mappedRow(row.date, row.asset, row.quantity, -proceeds, 0.0L, "crypto_viban_exchange",
                           crypto_viban_exchange, row.description, hash, row.currency);
            TransactionStruct s = tx.getTransactionStruct();
            // To-side: the proceeds before the withheld tax, like a flatex
            // sale; the difference to the native is the tax paid.
            s.toCurrencyType = row.currency;
            s.toAmount = proceeds + row.tax;
            tx.fromTransactionStruct(s);
            break;
        }
        case Kind::Reward:
            tx = mappedRow(row.date, row.asset, row.quantity, 0.0L, row.quantity, "admin_wallet_credited",
                           admin_wallet_credited, row.description, hash, "EUR");
            break;
        case Kind::TransferIn:
            tx = mappedRow(row.date, row.asset, row.quantity, 0.0L, 0.0L, "crypto_deposit", crypto_deposit,
                           row.description, hash, "EUR");
            break;
        case Kind::TransferOut:
            tx = mappedRow(row.date, row.asset, row.quantity, 0.0L, 0.0L, "crypto_withdrawal", crypto_withdrawal,
                           row.description, hash, "EUR");
            break;
        default:
            return std::nullopt;
    }
    // EUR rows only: the day's rate converts the native of a foreign row, not this tag. A coin sale's tag is read
    // against its to-side, which stays in the row's currency.
    if ((row.kind == Kind::Buy || row.kind == Kind::Sell) && row.fee > 0.0 &&
        (row.currency == "EUR" || (row.kind == Kind::Sell && !IdUtil::isIsin(row.asset)))) {
        TransactionStruct s = tx.getTransactionStruct();
        s.notes = withNotesFee(s.notes, static_cast<double>(row.fee));
        tx.fromTransactionStruct(s);
    }
    tx.setParty(row.party);
    return tx;
}

//! One row of the file with what its legs share. Each leg made takes the next transaction id.
class MappedLine {
public:
    const MappedCsv::Row &row;
    const MappedCsv::Profile &profile;
    const std::string hash;
    const std::string kindText;
    const std::string description;
    const bool earning;
    //! Tax withheld on income is its own row: the income stays gross.
    const bool withheldTax;
    //! A trade's fee is part of its cash; on any other row it is a payment
    //! of its own, so the row keeps the amount the file names.
    const bool ownFee;

    MappedLine(const MappedCsv::Row &row, const MappedCsv::Profile &profile)
        : row(row), profile(profile), hash(hashOf(MappedCsv::kindToken(row.kind))),
          kindText(profile.name + " " + (row.word.empty() ? MappedCsv::kindToken(row.kind) : row.word)),
          description(describe(row)), earning(isEarning(row)),
          withheldTax((row.kind == Kind::Dividend || row.kind == Kind::Interest) && row.tax > 0.0),
          ownFee(row.fee > 0.0 && row.kind != Kind::Buy && row.kind != Kind::Sell && row.kind != Kind::Fee) {}

    //! The cash leg: the gross amount less what the row's fee and tax took.
    BaseTransaction cashRow() const {
        long double cash = row.cash;
        if (row.kind == Kind::Buy) cash -= row.fee;
        if (row.kind == Kind::Sell) cash -= row.fee + row.tax;
        return withParty(mappedRow(row.date, row.currency, cash, earning ? 0.0L : cash, 0.0L, kindText,
                                   ttConverter(kindText), description, hash, row.currency));
    }

    BaseTransaction taxRow() const {
        const std::string taxKind = profile.name + " TAX";
        return withParty(mappedRow(row.date, row.currency, -row.tax, 0.0L, 0.0L, taxKind, ttConverter(taxKind),
                                   description, hashOf("TAX"), row.currency));
    }

    BaseTransaction cashFeeRow() const {
        const std::string feeKind = profile.name + " " + MappedCsv::kindToken(Kind::Fee);
        return withParty(mappedRow(row.date, row.currency, -row.fee, -row.fee, 0.0L, feeKind, ttConverter(feeKind),
                                   description, hashOf(MappedCsv::kindToken(Kind::Fee)), row.currency));
    }

    BaseTransaction cardRow() const { return onCard(row.cash, hash); }

    BaseTransaction cardFeeRow() const {
        BaseTransaction fee = onCard(-row.fee, hashOf(MappedCsv::kindToken(Kind::Fee)));
        TransactionParser::convertNativeToEur(fee);
        return fee;
    }

private:
    using Kind = MappedCsv::Kind;

    //! The kind token rides the hash: later passes (tax, income) read
    //! the row's kind without the profile.
    std::string hashOf(const std::string &token) const {
        return (profile.domestic ? RowHash::kMappedDomestic : RowHash::kMapped) + profile.id + ":" + token +
               (row.id.empty() ? "" : ":" + row.id);
    }

    static bool isEarning(const MappedCsv::Row &row) {
        return row.kind == Kind::Dividend || row.kind == Kind::Interest || row.kind == Kind::Tax;
    }

    //! Income names its security: the tax pass tells a fund distribution from a dividend by the ISIN.
    static std::string describe(const MappedCsv::Row &row) {
        if (!isEarning(row) || row.asset.empty() || row.description.find(row.asset) != std::string::npos)
            return row.description;
        return row.description + (row.description.empty() ? "" : " ") + row.asset;
    }

    BaseTransaction withParty(BaseTransaction tx) const {
        tx.setParty(row.party);
        return tx;
    }

    BaseTransaction onCard(long double amount, const std::string &rowHash) const {
        BaseTransaction tx = withParty(mappedRow(row.date, row.currency, amount, amount, 0.0L, profile.name, STRING,
                                                 row.description, rowHash, row.currency));
        if (profile.target == MappedCsv::Target::Bank) tx.setSource(RowSourceTag::kBank);
        return tx;
    }
};

} // namespace

//! One run of importMapped, under its lock.
struct TransactionManager::MappedImport {
    using Kind = MappedCsv::Kind;

    TransactionManager &to;
    const MappedCsv::Profile &profile;
    // Duplicates are rows an EARLIER file booked; identical rows inside
    // this file are separate rows.
    const std::set<AppendKey> beforeCrypto = to.appendCryptoKeys_;
    const std::set<AppendKey> beforeCard = to.appendCardKeys_;
    const MappedIndex cryptoIndex = mappedIndexOf(to.transactions, to.restoredBase_);
    const MappedIndex cardIndex = mappedIndexOf(to.cardTransactions, to.restoredBase_);
    // Stored rows a row of this file already refreshed: of two equal rows each gets its own.
    std::set<std::pair<bool, size_t>> taken = {};

    size_t booked = 0;
    size_t duplicates = 0;
    size_t updated = 0;
    size_t unconverted = 0;
    size_t cashOnly = 0;   // money movements of a profile that books no cash

    void book(const MappedCsv::Row &row) {
        const MappedLine line(row, profile);
        // A card file's payments are its card wallet's alone (no cash account
        // behind it here): a cash leg too would count each one twice.
        const bool cardLedger = profile.target == MappedCsv::Target::Card || profile.target == MappedCsv::Target::Bank;
        if (!cardLedger && bookSwapRow(line)) return;
        const bool cash = profile.bookCash && !cardLedger && row.kind != Kind::Reward &&
                          row.kind != Kind::TransferIn && row.kind != Kind::TransferOut;
        if (cash && !bookCash(line)) return;
        if (row.kind == Kind::Card || cardLedger) bookCard(line, cash);
        else bookPosition(line, cash);
    }

private:
    //! The stored row [fresh] repeats, as an index into its bucket: the one with its reference first.
    std::optional<size_t> twinOf(bool card, const BaseTransaction &fresh, bool freeOnly) const {
        const auto &index = card ? cardIndex : cryptoIndex;
        const auto at = index.find(appendKeyOf(fresh, to.restoredBase_));
        if (at == index.end()) return std::nullopt;
        const auto &bucket = card ? to.cardTransactions : to.transactions;
        std::optional<size_t> twin;
        for (size_t i: at->second) {
            if (freeOnly && taken.count({card, i}) > 0) continue;
            if (!sameMappedAccount(bucket[i], fresh, profile.name)) continue;
            if (bucket[i].getTransactionHash() == fresh.getTransactionHash()) return i;
            if (!twin) twin = i;
        }
        return twin;
    }

    //! true = an earlier file booked [fresh]; a mapped row of another account does not count.
    bool bookedBefore(bool card, const BaseTransaction &fresh) const {
        const AppendKey key = appendKeyOf(fresh, to.restoredBase_);
        const auto &before = card ? beforeCard : beforeCrypto;
        if (before.count(key) == 0) {
            // A row restored from an export without hashes has no transaction id.
            if (key.reference.empty()) return false;
            AppendKey bare = key;
            bare.reference.clear();
            return before.count(bare) > 0;
        }
        return (card ? cardIndex : cryptoIndex).count(key) == 0 || twinOf(card, fresh, false).has_value();
    }

    //! true = the stored twin of [fresh] took its hash and text.
    bool refresh(bool card, const BaseTransaction &fresh) {
        const auto twin = twinOf(card, fresh, true);
        if (!twin) return false;
        taken.insert({card, *twin});
        BaseTransaction &stored = (card ? to.cardTransactions : to.transactions)[*twin];
        const TransactionData now = fresh.getTransactionData();
        // Booked while its day had no EUR rate, and the file read again with one.
        const std::string code = leadingNotesCurrency(stored.getNotes());
        const bool rated = !code.empty() && code != "EUR" && notesConvertedToEur(now.notes);
        if (!rated && stored.getTransactionHash() == fresh.getTransactionHash() &&
            stored.getTransactionData().description == now.description && stored.getParty() == fresh.getParty() &&
            stored.getSource() == fresh.getSource()) {
            return false;
        }
        stored.setTransactionHash(fresh.getTransactionHash());
        stored.setDescription(now.description);
        stored.setParty(fresh.getParty());
        stored.setSource(fresh.getSource());   // an own export names no bank account
        if (rated) {
            stored.setNativeAmount(now.nativeAmount);
            stored.setNotes(now.notes);
        }
        auto &walletMap = card ? to.cardWallets : to.wallets;
        const std::string walletName = card ? stored.getTransactionData().transactionTypeString : stored.getCurrencyType();
        if (const auto w = walletMap.find(walletName); w != walletMap.end()) w->second.updateTransaction(stored);
        return true;
    }

    //! A row an earlier file booked: [changed] = this one refreshed it.
    void countRepeat(bool changed) { ++(changed ? updated : duplicates); }

    void addCurrency(const std::string &c) {
        if (std::find(to.currencies.begin(), to.currencies.end(), c) == to.currencies.end()) to.currencies.push_back(c);
    }

    void addCashRow(BaseTransaction tx) {
        to.getOrCreateWallet(to.wallets, tx.getCurrencyType()).addTransaction(tx);
        to.transactions.push_back(tx);
        to.appendCryptoKeys_.insert(appendKeyOf(tx, to.restoredBase_));
    }

    void addCardRow(BaseTransaction tx) {
        to.getOrCreateWallet(to.cardWallets, profile.name).addTransaction(tx);
        to.cardTransactions.push_back(tx);
        to.appendCardKeys_.insert(appendKeyOf(tx, to.restoredBase_));
    }

    //! true = the row is a swap of two coins, and counted.
    bool bookSwapRow(const MappedLine &line) {
        std::optional<BaseTransaction> swap = mappedSwap(line.row, line.hash);
        if (!swap) return false;
        if (bookedBefore(false, *swap)) {
            countRepeat(refresh(false, *swap));
            return true;
        }
        to.bookSwap(*swap);
        to.transactions.push_back(*swap);
        to.appendCryptoKeys_.insert(appendKeyOf(*swap, to.restoredBase_));
        addCurrency(swap->getCurrencyType());
        addCurrency(swap->getToCurrencyType());
        ++booked;
        return true;
    }

    //! Books the cash leg with its tax and fee; false = an earlier file booked the row (refreshed and counted).
    bool bookCash(const MappedLine &line) {
        const BaseTransaction tx = line.cashRow();
        if (bookedBefore(false, tx)) {
            refreshAllLegs(line, tx);
            return false;
        }
        addCashRow(tx);
        addCurrency(line.row.currency);
        if (line.withheldTax) addCashRow(line.taxRow());
        if (line.ownFee) addCashRow(line.cashFeeRow());
        return true;
    }

    void refreshAllLegs(const MappedLine &line, const BaseTransaction &cash) {
        bool changed = refresh(false, cash);
        if (line.withheldTax) changed = refresh(false, line.taxRow()) || changed;
        if (line.ownFee) changed = refresh(false, line.cashFeeRow()) || changed;
        if (!line.row.asset.empty() && line.row.quantity != 0.0) {
            // The position leg of the same row (no key of its own): its stored twin by text, amount, day.
            if (auto asset = mappedAssetLeg(line.row, line.hash)) {
                TransactionParser::convertNativeToEur(*asset);
                changed = refresh(false, *asset) || changed;
            }
        }
        if (line.row.kind == Kind::Card) {
            BaseTransaction card = line.cardRow();
            TransactionParser::convertNativeToEur(card);
            changed = refresh(true, card) || changed;
            if (line.ownFee) changed = refresh(true, line.cardFeeRow()) || changed;
        }
        countRepeat(changed);
    }

    void bookCard(const MappedLine &line, bool cashBooked) {
        BaseTransaction card = line.cardRow();
        // Only the EUR value is converted; the amount, which the
        // duplicate and taught-link keys read, stays the file's.
        if (!TransactionParser::convertNativeToEur(card)) ++unconverted;
        if (bookedBefore(true, card)) {
            if (cashBooked) {
                ++booked;
                return;
            }
            bool changed = refresh(true, card);
            if (line.ownFee) changed = refresh(true, line.cardFeeRow()) || changed;
            countRepeat(changed);
            return;
        }
        addCardRow(card);
        if (line.ownFee) addCardRow(line.cardFeeRow());
        to.hasCardTxData = true;
        if (std::find(to.cardTxTypes.begin(), to.cardTxTypes.end(), profile.name) == to.cardTxTypes.end())
            to.cardTxTypes.push_back(profile.name);
        ++booked;
    }

    void bookPosition(const MappedLine &line, bool cashBooked) {
        const MappedCsv::Row &row = line.row;
        std::optional<BaseTransaction> leg;
        if (!row.asset.empty() && row.quantity != 0.0) leg = mappedAssetLeg(row, line.hash);
        if (!leg) {
            ++(cashBooked ? booked : cashOnly);
            return;
        }
        BaseTransaction &tx = *leg;
        // A cost in another currency is EUR at the day's rate; without a
        // rate yet the code stays in the notes (FXNEEDS asks for it, the
        // re-import after the fetch converts it).
        if (!TransactionParser::convertNativeToEur(tx)) ++unconverted;
        if (!cashBooked) {
            // A position leg without a cash row: its own duplicate key.
            if (bookedBefore(false, tx)) {
                countRepeat(refresh(false, tx));
                return;
            }
            to.appendCryptoKeys_.insert(appendKeyOf(tx, to.restoredBase_));
        }
        to.getOrCreateWallet(to.wallets, row.asset).addTransaction(tx);
        to.transactions.push_back(tx);
        addCurrency(row.asset);
        ++booked;
    }
};

size_t TransactionManager::importMapped(const std::vector<std::string> &lines, const MappedCsv::Profile &profile) {
    std::lock_guard<std::mutex> lock(mutex);
    const MappedCsv::Result parsed = MappedCsv::parse(lines, profile);
    failedLines = parsed.errors.size();
    if (parsed.header < 0) {
        FileLog::e("TransactionManager", "Mapped import (" + profile.id + "): the header was not found");
        return 0;
    }

    const int firstNewId = BaseTransaction::getTxIdCounter();
    MappedImport run{*this, profile};
    size_t seen = 0;
    for (const auto &row: parsed.rows) {
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionManager", "Parse budget exceeded: mapped import stopped early");
            ParseBudget::markCut(static_cast<int>(parsed.rows.size() - seen));
            break;
        }
        ++seen;
        run.book(row);
    }

    if (const size_t dropped = dropBookedBlockPitOverlaps(firstNewId); dropped > 0) {
        run.booked -= std::min(run.booked, dropped);
        run.duplicates += dropped;
    }
    redrawSwapCosts();
    hasTxData = hasTxData || !transactions.empty();
    appendedDuplicateSkips_ += run.duplicates + run.updated;
    isReadyFlag = true;
    if (run.unconverted > 0) {
        FileLog::w("TransactionManager", std::to_string(run.unconverted) +
                                                 " mapped row(s) kept in their currency: no EUR rate yet");
    }
    FileLog::i("TransactionManager", "Mapped import (" + profile.id + "): " + std::to_string(run.booked) +
                                             " row(s) booked, " + std::to_string(run.duplicates) + " already booked, " +
                                             std::to_string(run.updated) + " updated in place, " +
                                             std::to_string(parsed.ignored) + " ignored, " +
                                             std::to_string(run.cashOnly) + " money movement(s) left out, " +
                                             std::to_string(parsed.errors.size()) + " unreadable");
    return run.booked;
}
