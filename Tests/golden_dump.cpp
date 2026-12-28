// Golden dump: every fixture (or the files given) through its detected
// import path, then the whole query surface as text - live, with entries of
// the user, after a save + load and after an own-export restore. Two builds' dumps diff to nothing
// when a change moved code without changing behaviour (Tests/golden.sh).
// Some outputs follow the wall clock (FIRE, the current tax year), so only
// dumps taken on the same day compare.
#include "../library.h"
#include "../MappedCsv.h"
#include "../SheetSerde.h"
#include "../Util/Utf16.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// Every dump saves and loads there: two at the same time need a folder each.
const std::string kWork = std::getenv("NF_GOLDEN_WORK") ? std::getenv("NF_GOLDEN_WORK") : "/tmp/nf_golden_work";
constexpr int kModeCustom = 3;

// The suite's own mapping profiles for the mapped fixtures (test_mapped.cpp
// builds them in code; these are their MappedCsv::toLine form).
std::string profileFor(const std::string &file) {
    if (file == "mapped_broker.csv")
        return "MP;u-broker;Broker;d=%3B|dc=,|df=%25d.%25m.%25Y|hr=0|sig=datum%3Btyp%3Bisin%3Bbezeichnung%3Bstück%3Bkurs%3Bbetrag%3Bgebühr%3Bsteuer%3Bwährung%3Breferenz|c.amount=Betrag|c.currency=Währung|c.date=Datum|c.fee=Gebühr|c.id=Referenz|c.isin=ISIN|c.kind=Typ|c.name=Bezeichnung|c.price=Kurs|c.quantity=Stück|c.tax=Steuer|k.Einzahlung=DEPOSIT|k.Kauf=BUY|k.Verkauf=SELL|k.Ausschüttung=DIVIDEND|k.Zinsen=INTEREST|k.Steuer=TAX|k.Gebühr=FEE|kd=IGNORE|sg=bykind|cu=EUR|t=securities|cl=1";
    if (file == "mapped_exchange.csv")
        return "MP;u-exchange;Exchange;d=,|dc=.|df=auto|hr=0|c.amount=EUR Amount|c.asset=Asset|c.date=Date|c.fee=Fee|c.id=TxID|c.kind=Type|c.quantity=Quantity|k.Deposit=DEPOSIT|k.Buy=BUY|k.Reward=REWARD|k.Sell=SELL|k.Withdrawal=WITHDRAWAL|k.Send=TRANSFER_OUT|kd=IGNORE|sg=asis|cu=EUR|t=crypto|cl=1";
    if (file == "mapped_bank.csv")
        return "MP;u-bank;Bank;d=%3B|dc=,|df=%25d.%25m.%25Y|hr=2|sig=buchungsdatum%3Bempfänger%3Bverwendungszweck%3Bbetrag (eur)|c.amount=Betrag (EUR)|c.date=Buchungsdatum|c.description=Empfänger|kd=CARD|sg=asis|cu=EUR|t=card|cl=0";
    if (file == "flatex_depot.csv") return MappedCsv::toLine(MappedCsv::flatexDepot());
    return "";
}

std::vector<std::string> splitLines(const std::string &text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

// The app hands the core UTF-8 whatever the file is in: a UTF-16 bank export (byte order mark) is converted here.
std::vector<std::string> readLines(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), {});
    const bool little = bytes.rfind("\xFF\xFE", 0) == 0;
    if (!little && bytes.rfind("\xFE\xFF", 0) != 0) return splitLines(bytes);
    std::u16string units;
    for (size_t i = 2; i + 1 < bytes.size(); i += 2) {
        const auto a = static_cast<unsigned char>(bytes[i]), b = static_cast<unsigned char>(bytes[i + 1]);
        units.push_back(static_cast<char16_t>(little ? a | b << 8 : a << 8 | b));
    }
    return splitLines(utf16ToUtf8(units));
}

std::string num(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.10g", v);
    return buf;
}

// A stable synthetic price per key, so priced views have numbers to show.
double syntheticPrice(const std::string &key) {
    unsigned h = 2166136261u;
    for (unsigned char c: key) h = (h ^ c) * 16777619u;
    return 0.5 + (h % 100000) / 100.0;
}

// Without the last 8 bytes: the number of the save, which is another in every run.
unsigned long long fnv1a(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), {});
    bytes.resize(bytes.size() < 8 ? 0 : bytes.size() - 8);
    unsigned long long h = 1469598103934665603ull;
    for (const char c: bytes) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return h;
}

void section(const std::string &name, const std::vector<std::string> &lines) {
    std::cout << "--- " << name << " (" << lines.size() << ")\n";
    for (const auto &l: lines) std::cout << l << "\n";
}

std::vector<std::string> query(const std::string &q) {
    auto lines = coreQuery(q);
    section("Q " + q, lines);
    return lines;
}

// Field [index] of the lines that start with one of [kinds], each once, at most [most], escaped as a query wants it.
std::vector<std::string> fieldsOf(const std::vector<std::string> &lines, const std::set<std::string> &kinds, size_t index,
                                  size_t most) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const auto &l: lines) {
        const auto f = SheetSerde::splitLine(l);
        if (out.size() == most) break;
        if (f.size() > index && kinds.count(f[0]) && !f[index].empty() && seen.insert(f[index]).second)
            out.push_back(SheetSerde::escapeField(f[index]));
    }
    return out;
}

// Entries of the user: without them the budget, merge, override and depot cash views answer nothing. The merchants and
// depots are the file's own. The time of the change is fixed and the goal out of reach (a reached one is stamped with
// the clock), or every save would differ.
void enterSheet() {
    std::vector<std::string> entries{
            "BG;gd-b1;GROCERIES;100", "BG;gd-b2;OTHER;50", "A;gd-a;Car;VEHICLE;7000;2026-01-01T12:00:00;-",
            "L;gd-l;Loan;9000;4;2024-01-01;2029-01-01;150", "G;gd-g;Fund;900000000000;-;ASSETS", "TO;gd-o1;2023",
            "TO;gd-o2;2025;NEUFIRST", "QW;gd-q;2025;3.5", "DD;gd-d;2025;IE00B4L5Y983;25;2025-07-18",
            "FI;4;-;-;7.1;15;-;-;2;-;-;-;-", "T;gd-t;2023-06-01T12:00:00;BUY;BTC;0.5;40;dca"};
    const auto merchants = fieldsOf(coreQuery("MERCHANTS;ALL"), {"MER"}, 1, 3);
    if (!merchants.empty()) entries.push_back("CM;gd-c;" + merchants[0] + ";SHOPPING");
    if (merchants.size() > 2) entries.push_back("MA;gd-m;" + merchants[1] + ";" + merchants[2]);
    size_t n = 0;
    for (const auto &depot: fieldsOf(coreQuery("DEPOTNAMES"), {"DN"}, 1, 4))
        entries.push_back("BK;gd-k" + std::to_string(++n) + ";depot:" + depot + ";2025-06-03;800");
    for (const auto &e: entries) {
        const auto taken = coreQuery("SHEETPUT;1750000000000;" + e);
        std::cout << "entry " << e << " -> " << (taken.empty() ? "" : taken.front()) << "\n";
    }
}

void dumpAll(const std::string &stage) {
    std::cout << "== " << stage << " modes=" << getActiveModes() << "\n";

    const auto currencies = getCurrencies();
    section("currencies", currencies);
    std::vector<double> prices;
    for (const auto &c: currencies) prices.push_back(syntheticPrice("PX;" + c));
    setPrice(prices);

    std::cout << "totals assets=" << num(getTotalValueOfAssets())
              << " spent=" << num(getTotalMoneySpent())
              << " bonus=" << num(getTotalBonus())
              << " assetsCard=" << num(getTotalValueOfAssetsCard())
              << " spentCard=" << num(getTotalMoneySpentCard())
              << " bonusCard=" << num(getTotalBonusCard()) << "\n";

    section("wallets", getWalletsAsStrings());
    section("cardWallets", getCardWalletsAsStrings());
    section("transactions", getTransactionsAsStrings());
    section("cardTransactions", getCardTransactionsAsStrings());
    section("dailySeries", getDailySeries());
    section("dailyWalletSeries", getDailyWalletSeries());
    section("uncostedLegs", getUncostedLegs());
    section("subDailySpent", getSubDailySpentSeries(3600, 0));
    section("subDailyWallet", getSubDailyWalletSeries(3600, 0));
    section("sheet", sheetSnapshot());
    section("alerts", alertCheck());

    std::vector<std::string> exported;
    for (const auto &l: splitLines(exportCsv()))
        if (l.rfind("# exported ", 0) != 0) exported.push_back(l);
    section("export", exported);

    for (const char *q: {"FXNEEDS", "OPEN", "CATEGORIES", "RECURRING", "MERGES", "HISTORY;ALL",
                         "SHEETOF", "PAYOUTS", "SPLITCHECK", "SWAPIN", "BANK", "BANKSERIES", "SPENDDAYS", "SPEND;ALL",
                         "HISTORY;GROCERIES", "FIRE;", "LOOKTHROUGH;REGION;", "LOOKTHROUGH;SECTOR;"})
        query(q);

    const auto needs = coreQuery("TAXNEEDS");
    section("Q TAXNEEDS", needs);
    std::string priceArg;
    for (const auto &n: needs) {
        if (!priceArg.empty()) priceArg += "|";
        priceArg += n + ";" + num(syntheticPrice(n));
    }
    query("TAX;" + priceArg);
    query("E1KV;" + priceArg);
    query("INCOME;" + priceArg);

    std::string joined;
    for (const auto &c: currencies) joined += (joined.empty() ? "" : "|") + c;
    query("SPENTBY;" + joined);
    query("SPENTBYSUB;3600;" + joined);
    query("PAIDIN;" + joined);

    for (const auto &merchant: fieldsOf(query("MERCHANTS;ALL"), {"MER"}, 1, 60)) {
        query("MERCHANTROWS;" + merchant);
        query("OVERRIDES;" + merchant);
    }
    for (const auto &key: fieldsOf(query("FLOWS"), {"FK", "FO", "FU"}, 1, 60)) query("FLOWCAND;" + key);
    for (const auto &l: query("DEPOTS")) {
        const auto f = SheetSerde::splitLine(l);
        if (f.size() > 2) query("DEPOTROWS;" + SheetSerde::escapeField(f[2]) + ";" + SheetSerde::escapeField(f[1]));
    }
    const auto depots = fieldsOf(query("DEPOTNAMES"), {"DN"}, 2, 20);
    for (const auto &depot: depots) query("FLOWBUYS;2000-01;2099-12;" + depot);

    const auto months = coreQuery("MONTHS");
    section("Q MONTHS", months);
    static const std::regex monthRe("\\d{4}-\\d{2}");
    std::set<std::string> seen;
    for (const auto &l: months) {
        std::smatch m;
        if (!std::regex_search(l, m, monthRe) || !seen.insert(m.str()).second) continue;
        for (const char *verb: {"SPEND;", "MERCHANTS;", "BUDGETS;", "WRAPUP;"})
            query(verb + m.str());
        for (const auto &depot: depots) query("DEPOTCASH;" + m.str() + ";" + depot);
    }
    // A file without a card or bank row has no spending month.
    for (const auto &depot: depots) query("DEPOTCASH;2025-12;" + depot);
}

void saveSection() {
    const std::string dir = kWork + "/save/";
    fs::remove_all(dir);
    fs::create_directories(dir);
    if (!save(dir)) {
        std::cout << "save: FAILED\n";
        return;
    }
    std::vector<std::string> names;
    for (const auto &e: fs::directory_iterator(dir)) names.push_back(e.path().filename().string());
    std::sort(names.begin(), names.end());
    std::cout << "--- save files (" << names.size() << ")\n";
    for (const auto &n: names)
        std::cout << n << " " << fs::file_size(dir + n) << " " << std::hex << fnv1a(dir + n) << std::dec << "\n";
    section("Q SHEETOF;<save>", coreQuery("SHEETOF;" + dir + "state"));
    loadData(dir);
    dumpAll("loaded");
}

void runLines(const std::string &name, const std::vector<std::string> &lines) {
    std::cout << "\n######## " << name << "\n";
    int mode = detectMode(lines);
    std::cout << "detectMode=" << mode << "\n";
    clearAll();
    sheetClear();
    coreQuery("FXSET;");
    bool ok = mode >= 0 && initWithData(lines, mode, kWork + "/core.log", 0);
    if (mode < 0) {
        // No detected source: the fixture's own profile, else the first
        // built-in mapping profile that reads it.
        std::vector<std::string> profiles = mappedBuiltins();
        const std::string own = profileFor(name);
        if (!own.empty()) profiles.insert(profiles.begin(), own);
        for (const auto &profile: profiles) {
            std::vector<std::string> withProfile{profile};
            withProfile.insert(withProfile.end(), lines.begin(), lines.end());
            if (initWithData(withProfile, kModeCustom, kWork + "/core.log", 0)) {
                std::cout << "profile: " << profile.substr(0, profile.find(';', 3)) << "\n";
                ok = true;
                break;
            }
        }
    }
    if (!ok) {
        std::cout << "init: FAILED\n";
        return;
    }
    std::cout << "init: OK cut=" << lastParseBudgetCut() << " unprocessed=" << lastParseUnprocessedRows() << "\n";
    dumpAll("live");
    enterSheet();
    dumpAll("with entries");

    std::vector<std::string> exportLines = splitLines(exportCsv());
    saveSection();

    if (initWithData(exportLines, 7, kWork + "/core.log", 0))
        dumpAll("restored");
    else
        std::cout << "restore: FAILED\n";
}

void runFile(const std::string &path) {
    runLines(fs::path(path).filename().string(), readLines(path));
}

// What no fixture holds. Not a fixture of its own: a file in between gives every later one other row ids.
void runBuiltIn() {
    runLines("(coin swaps)", {
            "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;Incoming Asset;Incoming Amount;"
            "Fee Asset (optional);Fee Amount (optional);Comment (optional);Trx. ID (optional);Source Type;Source Name",
            "20.03.2024 10:00:00;Kraken;Trade;ETH;0.5;SOL;10;;;;s2;API;Kraken",
            "10.03.2024 10:00:00;Kraken;Trade;BTC;0.1;ETH;1.5;;;;s1;API;Kraken",
            "01.03.2024 10:00:00;Kraken;Trade;EUR;6000;BTC;0.2;;;;b1;API;Kraken"});
    runLines("(unclear split)", {
            "Transaction ID,Timestamp,Transaction Type,In/Out,Amount Fiat,Fiat,Amount Asset,Asset,"
            "Asset market price,Asset market price currency,Asset class",
            "a1,2024-01-10T10:00:00Z,buy,outgoing,200.00,EUR,2,ACME,100,EUR,Stock (derivative)",
            "a2,2024-02-01T10:00:00Z,transfer,incoming,200.00,EUR,2,ACME,-,EUR,Stock (derivative)"});
}

} // namespace

int main(int argc, char **argv) {
    fs::create_directories(kWork);
    init(kWork + "/core.log", "");
    query("FXSET;USD;2025-01-02;0.9|CHF;2025-01-02;1.05");
    coreQuery("LOGLEVEL;6");   // errors only: the info lines carry timings
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) files.emplace_back(argv[i]);
    if (files.empty()) {
        for (const auto &e: fs::directory_iterator(NF_TX_CORE_TEST_DATA_DIR))
            // No imports: the save of an older build (a folder) and the pinned query lines.
            if (const std::string name = e.path().filename().string();
                e.is_regular_file() && name != "blockpit_10k.csv" && name.rfind("lines_", 0) != 0)
                files.push_back(e.path().string());
        std::sort(files.begin(), files.end());
    }
    for (const auto &f: files) runFile(f);
    if (argc == 1) runBuiltIn();
    return 0;
}
