// Golden dump: every fixture (or the files given) through its detected
// import path, then the whole query surface as text - live, after a save +
// load and after an own-export restore. Two builds' dumps diff to nothing
// when a change moved code without changing behaviour (Tests/golden.sh).
// Some outputs follow the wall clock (FIRE, the current tax year), so only
// dumps taken on the same day compare.
#include "../library.h"
#include "../MappedCsv.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

const std::string kWork = "/tmp/nf_golden_work";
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

std::vector<std::string> readLines(const std::string &path) {
    std::ifstream in(path);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) lines.push_back(line);
    return lines;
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

void query(const std::string &q) {
    section("Q " + q, coreQuery(q));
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
                         "MERCHANTS;ALL", "FIRE;", "LOOKTHROUGH;REGION;", "LOOKTHROUGH;SECTOR;"})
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

    const auto months = coreQuery("MONTHS");
    section("Q MONTHS", months);
    static const std::regex monthRe("\\d{4}-\\d{2}");
    std::set<std::string> seen;
    for (const auto &l: months) {
        std::smatch m;
        if (!std::regex_search(l, m, monthRe) || !seen.insert(m.str()).second) continue;
        for (const char *verb: {"SPEND;", "MERCHANTS;", "BUDGETS;", "WRAPUP;"})
            query(verb + m.str());
    }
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
    loadData(dir);
    dumpAll("loaded");
}

void runFile(const std::string &path) {
    std::cout << "\n######## " << fs::path(path).filename().string() << "\n";
    const auto lines = readLines(path);
    int mode = detectMode(lines);
    std::cout << "detectMode=" << mode << "\n";
    clearAll();
    bool ok = mode >= 0 && initWithData(lines, mode, kWork + "/core.log", 0);
    if (mode < 0) {
        // No detected source: the fixture's own profile, else the first
        // built-in mapping profile that reads it.
        std::vector<std::string> profiles = mappedBuiltins();
        const std::string own = profileFor(fs::path(path).filename().string());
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

    std::vector<std::string> exportLines = splitLines(exportCsv());
    saveSection();

    if (initWithData(exportLines, 7, kWork + "/core.log", 0))
        dumpAll("restored");
    else
        std::cout << "restore: FAILED\n";
}

} // namespace

int main(int argc, char **argv) {
    fs::create_directories(kWork);
    init(kWork + "/core.log", "");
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
    return 0;
}
