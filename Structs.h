
#ifndef NF_TX_CORE_STRUCTS_H
#define NF_TX_CORE_STRUCTS_H

#include <cstdint>
#include <string>
#include <ctime>
#include <sstream>
#include <memory>
#include "Enums.h"
// Third-party header: its warnings are not ours to fix.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "XML/rapidxml.hpp"
#include "XML/rapidxml_print.hpp"
#pragma GCC diagnostic pop
#include "Wallet/WalletStruct.h"

struct TransactionData {
    int transactionId{};
    int walletId = -1;
    int fromWalletId{};
    std::string description = {};
    std::tm transactionDate{};
    std::string currencyType = {};
    std::string toCurrencyType = {};
    std::string feeAsset = {};
    long double amount{};
    long double toAmount{};
    long double nativeAmount{};
    long double amountBonus{};
    int transactionTypeOrdinal = NONE;
    std::string transactionTypeString = {};
    std::string transactionHash = {};
    bool isOutsideTransaction = false;
    bool excludedFromTotals = false;
    std::string notes = {};
    std::string source = {};
    std::string party = {};
    //! Where the row's money or asset sits (Depot::keyOf); set for the app's
    //! row list only, never saved.
    std::string depot = {};
    //! Not in the XML: guessed there (TransactionManager::guessCopyRoles).
    CopyRole copyRole = CopyRole::Row;

    [[nodiscard]] TransactionStruct getTransactionStruct() const {
        TransactionStruct transactionStruct;
        transactionStruct.transactionId = transactionId;
        transactionStruct.walletId = walletId;
        transactionStruct.fromWalletId = fromWalletId;
        transactionStruct.description = description;
        transactionStruct.transactionDate = transactionDate;
        transactionStruct.currencyType = currencyType;
        transactionStruct.toCurrencyType = toCurrencyType;
        transactionStruct.feeAsset = feeAsset;
        transactionStruct.amount = amount;
        transactionStruct.toAmount = toAmount;
        transactionStruct.nativeAmount = nativeAmount;
        transactionStruct.amountBonus = amountBonus;
        transactionStruct.transactionType = static_cast<TransactionType>(transactionTypeOrdinal);
        transactionStruct.transactionTypeString = transactionTypeString;
        transactionStruct.transactionHash = transactionHash;
        transactionStruct.isOutsideTransaction = isOutsideTransaction;
        transactionStruct.excludedFromTotals = excludedFromTotals;
        transactionStruct.notes = notes;
        transactionStruct.source = source;
        transactionStruct.party = party;
        transactionStruct.copyRole = copyRole;
        return transactionStruct;
    }

    [[nodiscard]] std::string serializeToXml() const {
        return serializeToXml(*this);
    }

    //! Utility function to serialize a TransactionData struct to XML
    static std::string serializeToXml(const TransactionData &transaction) {
        rapidxml::xml_document<> doc;

        auto *root = doc.allocate_node(rapidxml::node_element, "TransactionData");
        doc.append_node(root);

        // Node names/values must be allocated inside the document: they
        // are read at print time, long after the lambda has run.
        auto addNode = [&](const std::string &nodeName, const std::string &value) {
            auto *node = doc.allocate_node(rapidxml::node_element,
                                           doc.allocate_string(nodeName.c_str()),
                                           doc.allocate_string(value.c_str()));
            root->append_node(node);
        };

        // Add nodes for each field in the TransactionData struct
        addNode("transactionId", std::to_string(transaction.transactionId));
        addNode("walletId", std::to_string(transaction.walletId));
        addNode("fromWalletId", std::to_string(transaction.fromWalletId));
        addNode("description", transaction.description);

        // Format the date and time as a string
        char dateTimeStr[20];
        std::strftime(dateTimeStr, sizeof(dateTimeStr), "%Y-%m-%d %H:%M:%S",
                      &transaction.transactionDate);
        std::string dateTimeString = std::string(dateTimeStr);
        addNode("transactionDate", dateTimeString);

        addNode("currencyType", transaction.currencyType);
        addNode("toCurrencyType", transaction.toCurrencyType);
        addNode("feeAsset", transaction.feeAsset);
        // As the save holds them: the text (it keys a mark) must not change with a load.
        addNode("amount", std::to_string(static_cast<double>(transaction.amount)));
        addNode("toAmount", std::to_string(static_cast<double>(transaction.toAmount)));
        addNode("nativeAmount", std::to_string(static_cast<double>(transaction.nativeAmount)));
        addNode("amountBonus", std::to_string(static_cast<double>(transaction.amountBonus)));
        addNode("tTO", std::to_string(transaction.transactionTypeOrdinal));
        addNode("tTS", transaction.transactionTypeString);
        addNode("transactionHash", transaction.transactionHash);
        addNode("outTx", transaction.isOutsideTransaction ? "true" : "false");
        addNode("excludedFromTotals", transaction.excludedFromTotals ? "true" : "false");
        addNode("notes", transaction.notes);
        addNode("source", transaction.source);
        addNode("party", transaction.party);
        if (!transaction.depot.empty()) addNode("depot", transaction.depot);

        std::string xmlString;
        rapidxml::print(std::back_inserter(xmlString), doc, 0);
        return xmlString;
    }

    //! Utility function to remove the XML header from a string
    static void removeXmlHeader(std::string &xmlContent) {
        size_t headerStart = xmlContent.find("<?xml version='");
        if (headerStart != std::string::npos) {
            size_t headerEnd = xmlContent.find("?>", headerStart);
            xmlContent.erase(headerStart, headerEnd - headerStart + 2); // +2 to remove '?>'
        }
    }

    //! An element's text with its references decoded: the five predefined
    //! entities and numeric ones (as UTF-8). A '&' that starts none of them
    //! stays literal - hand-built XML may carry raw text.
    static std::string decodeXmlText(const std::string &text) {
        if (text.find('&') == std::string::npos) return text;
        std::string out;
        out.reserve(text.size());
        size_t i = 0;
        while (i < text.size()) {
            if (text[i] != '&') {
                out += text[i++];
                continue;
            }
            const size_t semi = text.find(';', i + 1);
            if (semi == std::string::npos || semi - i > 10) {
                out += text[i++];
                continue;
            }
            const std::string name = text.substr(i + 1, semi - i - 1);
            char single = 0;
            if (name == "amp") single = '&';
            else if (name == "lt") single = '<';
            else if (name == "gt") single = '>';
            else if (name == "quot") single = '"';
            else if (name == "apos") single = '\'';
            if (single != 0) {
                out += single;
                i = semi + 1;
                continue;
            }
            unsigned long code = 0;
            bool numeric = name.size() > 1 && name[0] == '#';
            if (numeric) {
                const bool hex = name[1] == 'x' || name[1] == 'X';
                const size_t start = hex ? 2 : 1;
                numeric = start < name.size();
                for (size_t k = start; numeric && k < name.size(); ++k) {
                    const char c = name[k];
                    int digit = -1;
                    if (c >= '0' && c <= '9') digit = c - '0';
                    else if (hex && c >= 'a' && c <= 'f') digit = c - 'a' + 10;
                    else if (hex && c >= 'A' && c <= 'F') digit = c - 'A' + 10;
                    if (digit < 0) numeric = false;
                    else code = code * (hex ? 16 : 10) + digit;
                }
                numeric = numeric && code > 0 && code <= 0x10FFFF && (code < 0xD800 || code > 0xDFFF);
            }
            if (!numeric) {
                out += text[i++];
                continue;
            }
            if (code < 0x80) {
                out += static_cast<char>(code);
            } else if (code < 0x800) {
                out += static_cast<char>(0xC0 | (code >> 6));
                out += static_cast<char>(0x80 | (code & 0x3F));
            } else if (code < 0x10000) {
                out += static_cast<char>(0xE0 | (code >> 12));
                out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (code & 0x3F));
            } else {
                out += static_cast<char>(0xF0 | (code >> 18));
                out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
                out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (code & 0x3F));
            }
            i = semi + 1;
        }
        return out;
    }

    //! Utility function to deserialize a TransactionData struct from XML
    void deserializeFromXml(const std::string &xml) {
        size_t pos = 0;

        std::string xmlContent = xml;
        removeXmlHeader(xmlContent);

        auto getTagValue = [&](const std::string &tag) -> std::string {
            size_t startTag = xmlContent.find("<" + tag + ">", pos);
            if (startTag == std::string::npos) {
                return "";
            }

            size_t endTag = xmlContent.find("</" + tag + ">", startTag);
            if (endTag == std::string::npos) {
                return "";
            }

            //pos = endTag + 1; //no double tags but unordered
            return decodeXmlText(xmlContent.substr(startTag + tag.length() + 2, endTag - startTag - tag.length() - 2));
        };

        transactionId = std::stoi(getTagValue("transactionId"));
        walletId = std::stoi(getTagValue("walletId"));
        fromWalletId = std::stoi(getTagValue("fromWalletId"));
        description = getTagValue("description");

        std::string dateTimeStr = getTagValue("transactionDate");
        std::sscanf(dateTimeStr.c_str(), "%d-%d-%d %d:%d:%d",
                    &transactionDate.tm_year, &transactionDate.tm_mon,
                    &transactionDate.tm_mday, &transactionDate.tm_hour,
                    &transactionDate.tm_min, &transactionDate.tm_sec);
        transactionDate.tm_year -= 1900; // Adjust year
        transactionDate.tm_mon -= 1;    // Adjust month

        currencyType = getTagValue("currencyType");
        toCurrencyType = getTagValue("toCurrencyType");
        feeAsset = getTagValue("feeAsset");
        amount = std::stold(getTagValue("amount"));
        toAmount = std::stold(getTagValue("toAmount"));
        nativeAmount = std::stold(getTagValue("nativeAmount"));
        amountBonus = std::stold(getTagValue("amountBonus"));
        transactionTypeOrdinal = std::stoi(getTagValue("tTO"));
        transactionTypeString = getTagValue("tTS");
        transactionHash = getTagValue("transactionHash");
        std::string outTx = getTagValue("outTx");
        isOutsideTransaction = (outTx == "true");
        excludedFromTotals = (getTagValue("excludedFromTotals") == "true");
        notes = getTagValue("notes");
        source = getTagValue("source");
        party = getTagValue("party");
    }


};

struct WalletData {
    int walletId{};
    std::string currencyType = {};
    double balance{};
    double nativeBalance{};
    double bonusBalance{};
    double moneySpent{};
    bool isOutsideWallet{};
    std::string notes = {};

    [[nodiscard]] WalletStruct getWalletStruct() const {
        WalletStruct walletStruct;
        walletStruct.walletId = walletId;
        walletStruct.currencyType = currencyType;
        walletStruct.balance = balance;
        walletStruct.nativeBalance = nativeBalance;
        walletStruct.bonusBalance = bonusBalance;
        walletStruct.moneySpent = moneySpent;
        walletStruct.isOutsideWallet = isOutsideWallet;
        walletStruct.notes = notes;
        return walletStruct;
    }


    //! Utility function to serialize a WalletData struct to XML
    [[nodiscard]] std::string serializeToXml() const {
        return serializeToXml(*this);
    }

    //! Utility function to serialize a WalletData struct to XML
    static std::string serializeToXml(const WalletData &wallet) {
        rapidxml::xml_document<> doc;

        auto *root = doc.allocate_node(rapidxml::node_element, "WalletData");
        doc.append_node(root);

        // Node names/values must live as long as the document.
        auto addNode = [&](const std::string &nodeName, const std::string &value) {
            auto *node = doc.allocate_node(rapidxml::node_element,
                                           doc.allocate_string(nodeName.c_str()));
            node->value(doc.allocate_string(value.c_str()));
            root->append_node(node);
        };

        // Add nodes for each field in the WalletData struct
        addNode("walletId", std::to_string(wallet.walletId));
        addNode("currencyType", wallet.currencyType);
        addNode("balance", std::to_string(wallet.balance));
        addNode("nativeBalance", std::to_string(wallet.nativeBalance));
        addNode("bonusBalance", std::to_string(wallet.bonusBalance));
        addNode("moneySpent", std::to_string(wallet.moneySpent));
        addNode("isOutsideWallet", wallet.isOutsideWallet ? "true" : "false");
        addNode("notes", wallet.notes);

        // Convert the document to a string
        std::string xmlString;
        rapidxml::print(std::back_inserter(xmlString), doc, 0);
        return xmlString;
    }

    //! Utility function to deserialize a WalletData struct from XML
    static void deserializeFromXml(const std::string &xml, WalletData &wallet) {
        size_t pos = 0;

        auto getTagValue = [&](const std::string &tag) -> std::string {
            size_t startTag = xml.find("<" + tag + ">", pos);
            if (startTag == std::string::npos) {
                return "";
            }

            size_t endTag = xml.find("</" + tag + ">", startTag);
            if (endTag == std::string::npos) {
                return "";
            }

            pos = endTag + 1;
            return TransactionData::decodeXmlText(
                    xml.substr(startTag + tag.length() + 2, endTag - startTag - tag.length() - 2));
        };

        wallet.walletId = std::stoi(getTagValue("walletId"));
        wallet.currencyType = getTagValue("currencyType");
        wallet.balance = std::stold(getTagValue("balance"));
        wallet.nativeBalance = std::stold(getTagValue("nativeBalance"));
        wallet.bonusBalance = std::stold(getTagValue("bonusBalance"));
        wallet.moneySpent = std::stold(getTagValue("moneySpent"));
        wallet.isOutsideWallet = (getTagValue("isOutsideWallet") == "true");
        wallet.notes = getTagValue("notes");
    }
};


struct TransactionManagerState {
    bool hasTxData = false;
    bool hasCardTxData = false;
    bool isReadyFlag = false;
    int txIdCounter = 0;
    int walletIdCounter = 0;
    std::vector<std::string> currencies = {};
    std::vector<std::string> cardTxTypes = {};
    // The user-owned balance-sheet section (the core-serialized sheet
    // text, all collections in one line-based section). Transported here
    // so the v5 state file carries it; empty on every pre-v5 file.
    std::string balanceSheetText = {};
    // v6 tail: the manager was built from the app's own export (appends
    // compare at export precision), and the bucket rows no wallet books.
    bool restoredBase = false;
    std::vector<TransactionStruct> unbookedTransactions = {};
    std::vector<TransactionStruct> unbookedCardTransactions = {};
    // v10: the save the file belongs to; the wallet files carry the same. 0 = an older file.
    int64_t saveNumber = 0;
};

#endif //NF_TX_CORE_STRUCTS_H