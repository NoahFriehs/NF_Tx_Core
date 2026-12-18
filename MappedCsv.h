#ifndef NF_TX_CORE_MAPPEDCSV_H
#define NF_TX_CORE_MAPPEDCSV_H

#include <ctime>
#include <map>
#include <string>
#include <utility>
#include <vector>

//! Any CSV read through a mapping profile: which column carries which
//! field, the number and date formats, and the table that turns the file's
//! own kind words into row kinds. Pure: no TransactionManager access.
namespace MappedCsv {

enum class Kind {
    Buy, Sell, Deposit, Withdrawal, Dividend, Interest, Fee, Tax, Card, Reward, TransferIn, TransferOut, Ignore
};

//! AS_IS: the file's amounts carry the cash direction. NEGATE: they carry
//! it inverted. BY_KIND: the file holds magnitudes, the kind decides.
enum class Sign { AsIs, Negate, ByKind };

//! Where an asset row books: a coin wallet, a wallet per ISIN, or no asset
//! wallet at all (card / cash files; a bank account's statement).
enum class Target { Crypto, Securities, Card, Cash, Bank };

struct Profile {
    std::string id;
    std::string name;
    char delimiter = ',';
    //! '.', ',' or 0 = auto (the last of '.' / ',' in a number is the decimal mark).
    char decimal = 0;
    //! The date format ("%d.%m.%Y %H:%M"), or "auto" (ISO and German forms).
    std::string dateFormat = "auto";
    //! Lines before the header (a title block).
    int headerRows = 0;
    //! The normalized header line the auto-detect compares; empty = never auto-detected.
    std::string signature;
    //! Auto-detect by the presence of the mapped columns instead of the
    //! whole header (exports whose column set is only partly known).
    bool matchByColumns = false;
    //! field -> the header name of its column
    std::map<std::string, std::string> columns;
    //! file kind word -> kind; an exact (case-insensitive) match wins, else
    //! the longest word the cell contains.
    std::vector<std::pair<std::string, Kind>> kinds;
    Kind defaultKind = Kind::Ignore;
    Sign sign = Sign::AsIs;
    //! The currency when no currency column is mapped (or its cell is empty).
    std::string currency = "EUR";
    Target target = Target::Securities;
    //! Book the cash leg of each row into a cash wallet of its currency.
    bool bookCash = true;
    //! false = written without a real file (a built-in from research).
    bool verified = true;
    //! An Austrian bank or broker: it withholds the KESt (the E1kv "mit
    //! KESt-Abzug" column); the rows hash "mpd:" instead of "mp:".
    bool domestic = false;
    //! Keys this build does not know, kept and re-emitted.
    std::map<std::string, std::string> extra;
};

//! The fields a profile can map.
extern const std::vector<std::string> kFields;

struct Row {
    std::tm date{};
    Kind kind = Kind::Ignore;
    std::string word;          // the file's kind cell
    std::string asset;         // the wallet key (coin symbol / ISIN), empty = none
    std::string name;
    std::string currency;
    std::string description;
    std::string id;            // the export's own row id
    std::string party;         // iban=…|mandate=…|creditor=…|account=…[|name=… bank rows] (partyValue)
    double quantity = 0.0;     // signed by kind (+ in, - out)
    double cash = 0.0;         // the signed cash movement before fee and tax
    double fee = 0.0;          // magnitude
    double tax = 0.0;          // magnitude
    size_t line = 0;           // 1-based line in the file
};

struct Error {
    size_t line = 0;
    //! date | amount | quantity | columns
    std::string reason;
};

struct Result {
    std::vector<Row> rows;
    std::vector<Error> errors;
    size_t ignored = 0;
    //! The header line index, -1 = not found (nothing parsed).
    int header = -1;
};

//! "BUY", "SELL", ... and back; false for an unknown token.
std::string kindToken(Kind kind);
bool kindFromToken(const std::string &token, Kind &out);

//! The profile as a sheet line: MP;<id>;<name>;<k=v|k=v|...>, every field
//! percent-encoded so no raw ';' or '|' appears inside one.
std::string toLine(const Profile &profile);
//! false on a malformed line (shape, id, an unknown kind token, a bad value).
bool fromLine(const std::string &line, Profile &out);

//! The header index of [lines] for [profile]: by columns, by signature, or
//! the fixed header row when [forImport] (an explicit import needs no match).
int findHeader(const std::vector<std::string> &lines, const Profile &profile, bool forImport);

Result parse(const std::vector<std::string> &lines, const Profile &profile);

//! The built-in profiles (provisional ones carry verified = false).
const std::vector<Profile> &builtins();
//! flatex Depotumsätze, provisional and NOT among builtins(): flatex.at
//! offers no transaction CSV. Kept for a flatex.de / real export; usable as
//! an explicit profile line.
const Profile &flatexDepot();
//! The first built-in profile whose detection matches [lines], or nullptr.
const Profile *matchBuiltin(const std::vector<std::string> &lines);

//! The preview the mapping screen shows: SIG;<1|0> (the header matches
//! the profile's detection), HDR;<normalized header> (when one was found -
//! the signature to save), ROW;<date>;<kind>;<asset>;<qty>;<cash>;<fee>;
//! <tax>;<currency>;<description> for the first [maxRows] rows,
//! ERR;<line>;<reason> per failed row (first [maxRows]),
//! SUM;<rows>;<failed>;<ignored>;<assets>;<first date>;<last date>.
//! Fields are percent-encoded like the profile line.
std::vector<std::string> preview(const std::vector<std::string> &lines, const Profile &profile, size_t maxRows);

//! One value of a row's party ("iban", "mandate", "creditor", "account", "name"); "" = none.
std::string partyValue(const std::string &party, const std::string &key);

std::string encode(const std::string &s);
std::string decode(const std::string &s);
//! Lower-case, BOM, quotes and surrounding blanks removed.
std::string normalizeHeaderCell(const std::string &s);

//! Number parse with the profile's decimal mark ('\0' = auto): thousands
//! marks, blanks, currency signs, a trailing minus and (parentheses) for
//! negatives are understood. false when nothing numeric is left.
bool parseNumber(const std::string &raw, char decimal, double &out);
//! Date parse with a strptime-like format (%d %m %Y %y %H %M %S) or "auto".
bool parseDate(const std::string &raw, const std::string &format, std::tm &out);

} // namespace MappedCsv

#endif //NF_TX_CORE_MAPPEDCSV_H
