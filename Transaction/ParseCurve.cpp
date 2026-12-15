// BaseTransaction: the Curve card CSV rows.

#include <cctype>
#include <algorithm>
#include "BaseTransaction.h"
#include "../FileLog.h"
#include "../RowSource.h"
#include "../Util/Util.h"

//! Curve amounts use the comma as thousands separator ("1,234.56").
static long double parseCurveAmount(const std::string &s) {
    return std::stold(removeAllOccurrences(s, ','));
}

bool BaseTransaction::CurveColumns::fromHeader(const std::string &header, CurveColumns &out) {
    const auto names = splitCsvLine(header, ',');
    CurveColumns c;
    c.date = c.time = c.merchant = c.fundAmount = c.fundCurrency = -1;
    c.foreignAmount = c.foreignCurrency = c.cardName = c.cardLast4 = -1;
    c.type = c.category = c.notes = -1;
    auto starts = [](const std::string &s, const char *p) { return s.rfind(p, 0) == 0; };
    // Two columns for one role ("Date ..." twice) would stamp every row from
    // whichever comes last: such a header is not read.
    bool ambiguous = false;
    auto assign = [&ambiguous](int &slot, int idx) {
        if (slot >= 0) ambiguous = true;
        slot = idx;
    };
    for (size_t i = 0; i < names.size(); ++i) {
        const std::string &n = names[i];
        const int idx = static_cast<int>(i);
        if (starts(n, "Date")) assign(c.date, idx);
        else if (starts(n, "Time")) assign(c.time, idx);
        else if (n == "Merchant") assign(c.merchant, idx);
        else if (starts(n, "Txn Amount (Funding Card)")) assign(c.fundAmount, idx);
        else if (starts(n, "Txn Currency (Funding Card)")) assign(c.fundCurrency, idx);
        else if (starts(n, "Txn Amount (Foreign Spend)")) assign(c.foreignAmount, idx);
        else if (starts(n, "Txn Currency (Foreign Spend)")) assign(c.foreignCurrency, idx);
        else if (n == "Card Name") assign(c.cardName, idx);
        else if (starts(n, "Card Last 4")) assign(c.cardLast4, idx);
        else if (n == "Type") assign(c.type, idx);
        else if (n == "Category") assign(c.category, idx);
        else if (n == "Notes") assign(c.notes, idx);
    }
    if (ambiguous) {
        FileLog::w("BaseTransaction", "Curve header names one column role twice; not read as Curve");
        return false;
    }
    if (c.date < 0 || c.merchant < 0 || c.fundAmount < 0 || c.fundCurrency < 0 || c.type < 0) return false;
    c.count = names.size();
    out = c;
    return true;
}

void BaseTransaction::parseCurve(const std::string &txString, const CurveColumns &cols) {
    source = RowSourceTag::kCurve;
    auto tx = splitCsvLine(txString, ',');

    // splitCsvLine drops TRAILING empty fields, so a line ending in empty
    // columns (...,Groceries,,) splits short; its trailing commas pad them
    // back. A line short by more than its trailing commas is a broken row
    // (skipped by the caller).
    size_t trailingCommas = 0;
    while (trailingCommas < txString.size() && txString[txString.size() - 1 - trailingCommas] == ',') {
        ++trailingCommas;
    }
    if (tx.size() < cols.count && tx.size() + trailingCommas >= cols.count) {
        tx.resize(cols.count);
    }

    if (tx.size() != cols.count) {
        throw std::invalid_argument(
                "Curve line needs exactly " + std::to_string(cols.count) + " columns, got " +
                std::to_string(tx.size()));
    }
    auto field = [&](int i) { return i >= 0 ? tx[static_cast<size_t>(i)] : std::string(); };

    transactionId = nextTransactionId();
    std::string when = field(cols.date);
    const std::string time = field(cols.time);
    if (!time.empty() && when.find(' ') == std::string::npos) {
        when += " " + time + (time.size() == 5 ? ":00" : "");   // HH:MM -> HH:MM:SS
    }
    transactionDate = TimestampConverter::stringToTmCurve(when);
    description = field(cols.merchant);
    transactionTypeString = description;   // merchant-based wallet routing
    currencyType = field(cols.fundCurrency);
    amount = parseCurveAmount(field(cols.fundAmount));
    // Empty OR whitespace-only foreign spend means funding-only: the
    // funding amount is the native amount.
    const std::string foreign = field(cols.foreignAmount);
    nativeAmount = foreign.find_first_not_of(" \t") == std::string::npos ? amount
                                                                         : parseCurveAmount(foreign);
    toCurrencyType = field(cols.foreignCurrency);
    transactionHash = field(cols.cardName) + field(cols.cardLast4);
    transactionType = STRING;

    // Declined and refunded payments stay in the lists but apply no wallet
    // totals. Case-insensitive, and in German too ("Abgelehnte Zahlung",
    // "Erstattet"): the export names the status in the account's language.
    std::string type = field(cols.type);
    std::transform(type.begin(), type.end(), type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    excludedFromTotals = type.rfind("declined", 0) == 0 || type.rfind("refunded", 0) == 0 ||
                         type.rfind("abgelehnt", 0) == 0 || type.rfind("erstattet", 0) == 0 ||
                         type.find("ckerstattet") != std::string::npos;

    // Category + Notes are concatenated unconditionally (a trailing ": "
    // stays when Notes is empty).
    notes = field(cols.category) + ": " + field(cols.notes);
}
