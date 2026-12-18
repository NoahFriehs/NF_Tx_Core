#!/usr/bin/env python3
"""anonymize_stmk_export.py — turn a real Austrian giro-account CSV export
(Steiermärkische Bank und Sparkassen shape: 22 ';' columns, QUOTE_ALL,
UTF-16LE + BOM, LF, decimal comma, dot thousands, DD.MM.YYYY) into a
synthetic twin that may ride git and docs.

The input path comes from argv and stays on this machine; the script itself
carries no real value - every replacement is derived at runtime from the
input and deterministic (same input -> same twin). Outputs: --utf8 is the
committed test-fixture encoding (what the core parses after the app
normalizes a pick), --utf16 the byte-faithful master (BOM, LF, QUOTE_ALL)
for device SAF picks.

Kept (structure, no identity): header cells, delimiter/quoting/line
endings, row count, both date columns, currency, the sign of every amount,
the per-column fill pattern, the Mandats/Creditor pairing, the magnitude
class of every amount (it exercises the thousands-mark parse path).
Replaced: names, IBANs/BLZ/account numbers/BICs, amount magnitudes,
purposes/notes/references, the owner's own account identity.

Structural asserts run before anything is written; the run fails loudly on
any drift - including a real IBAN/reference cell or a non-generic real
name/purpose cell surfacing in either output. Generic vocabulary (account
names like "Girokonto", yes/no cells, pool words that a real cell may also
hold) is exempt by design.
"""
import argparse
import csv
import datetime
import hashlib
import io
import re
import sys

# Column lookup is by header name (public format info), never by position.
# Keys are umlaut-folded ASCII; the header is folded the same way.
COLUMNS = {
    "date": "buchungsdatum",
    "name": "partnername",
    "iban": "partner iban",
    "bic": "bic/swift",
    "account": "partner kontonummer",
    "blz": "bankleitzahl",
    "amount": "betrag",
    "currency": "waehrung",
    "details": "buchungs-details",
    "reference": "buchungsreferenz",
    "note": "notiz",
    "valuta": "valutadatum",
    "payment_ref": "zahlungsreferenz",
    "mandate": "mandats id",
    "creditor": "creditor id",
    "own_name": "eigener kontoname",
    "own_iban": "eigene iban",
    "recipient_check": "empfaenger-ueberpruefung",
    "registered_on": "diese iban ist registriert auf",
}
OPTIONAL = {"registered_on"}

# Generic synthetic pools - invented names and merchants, no real entity.
NAMES = ["Anna Green", "Ben Hall", "Clara West", "David North", "Eva South",
         "Familie Berg", "Handel GmbH", "Hermann Lloyd", "Idea Nord",
         "Jonas Creek", "Karlberg OG", "Lea Moon", "Muster Person",
         "Nova Smith", "Orange Tree", "Peter Silbe", "Quell Wasser",
         "Rosa Stein", "Smart Pay", "Tomas Klair", "Ultra Violett",
         "Verona Süd", "Willow Ltd", "Xenius AG", "Zeitgeist", "Yuval Stern"]
MERCHANTS = ["Supermarkt", "Drogerie", "Tankstelle", "Mobilfunk", "Miete",
             "Gehalt", "Freizeit", "Versicherung", "Restaurant", "Apotheke",
             "Online-Shopping", "ÖPNV-Ticket", "Bankgebühr", "Überweisung",
             "Möbelhaus", "Garage", 'Test "Zitat" GmbH', "Kaffee", "Bäckerei",
             "Fitness", "Alte Used", "Software", "Umlaute äöüß Prüfung"]
NOTES = ["Wiederholung", "Korrektur", "Gutschrift", "Remainder", "Rückerstattung"]

GENERIC_ACCOUNT_NAMES = {"girokonto", "sparkonto", "geldkonto", "konto"}
GENERIC_CELLS = GENERIC_ACCOUNT_NAMES | {"ja", "nein", "-"}
OWN_BLZ = "99999"          # synthetic, valid-shaped, not a real bank code
OWN_ACCOUNT = "4711"       # the classic placeholder number
PARTNER_BLZS = ["99999", "99998", "99997"]
FIXED_SEED = 0x5B21B60DEA7E3313  # deterministic across runs and machines
BIC_CHARS = "SZYBKPT29"


def norm(cell: str) -> str:
    """Lower-case, strip, fold German umlauts so headers match the keys."""
    text = cell.strip().lower()
    for plain, fold in (("ä", "ae"), ("ö", "oe"), ("ü", "ue"), ("ß", "ss")):
        text = text.replace(plain, fold)
    return text


def stable_index(cell: str, mod: int) -> int:
    """Stable 0..mod-1 index for a cell (same input cell -> same slot)."""
    digest = hashlib.blake2b(norm(cell).encode("utf-8"), digest_size=8).digest()
    return int.from_bytes(digest, "big") % mod


def splitmix64(state: int) -> tuple[int, int]:
    state = (state + 0x9E3779B97F4A7C15) & 0xFFFFFFFFFFFFFFFF
    z = state
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & 0xFFFFFFFFFFFFFFFF
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & 0xFFFFFFFFFFFFFFFF
    return (z ^ (z >> 31)) & 0xFFFFFFFFFFFFFFFF, state


def iban_check(blz: str, account: str) -> str:
    """ISO 7064 MOD 97-10 check digits for an AT IBAN (bban + AT00)."""
    body = blz + account.zfill(11) + "AT00"
    digits = "".join(str(int(c, 36)) for c in body)
    return f"{98 - int(digits) % 97:02d}"


def synth_iban(blz: str, account: str) -> str:
    return "AT" + iban_check(blz, account) + blz + account.zfill(11)


def synth_bic(cell: str) -> str:
    head = "".join(BIC_CHARS[stable_index(cell + str(i), len(BIC_CHARS))] for i in range(6))
    return head + "XXX"


def amount_digits(cell: str) -> tuple[int, bool]:
    """(integer digit count, negative) of a real amount cell."""
    text = cell.strip()
    negative = text.startswith("-")
    digits = text.lstrip("-").split(",")[0].replace(".", "").lstrip("0")
    return (1 if not digits else len(digits)), negative


def synth_amount(cell: str, row: int) -> str:
    digit_count, negative = amount_digits(cell)
    value, _ = splitmix64(FIXED_SEED + row * 0x2545F4914F6CDD1D)
    low = 10 ** (digit_count - 1) if digit_count > 1 else 0
    high = 10 ** digit_count - 1
    integer = low + value % (high - low + 1)
    _, state = splitmix64(FIXED_SEED + row * 0x9E3779B97F4A7C15 + 1)
    grouped = f"{integer:,}".replace(",", ".")
    return ("-" if negative else "") + f"{grouped},{state % 100:02d}"


def transform(real: list[list[str]], header: list[str]) -> list[list[str]]:
    index = {}
    for i, cell in enumerate(header):
        for key, name in COLUMNS.items():
            if norm(cell) == name:
                index[key] = i
    missing = [key for key in COLUMNS if key not in index and key not in OPTIONAL]
    if missing:
        raise SystemExit(f"header lacks columns: {missing}")

    ibans: dict[str, str] = {}
    blzs: dict[str, str] = {}
    accounts: dict[str, str] = {}
    bics: dict[str, str] = {}
    details: dict[str, str] = {}
    own_iban = synth_iban(OWN_BLZ, OWN_ACCOUNT)
    out: list[list[str]] = []

    for row, cells in enumerate(real):
        line = list(cells)

        def get(key: str) -> str:
            return line[index[key]].strip() if key in index else ""

        def put(key: str, value: str) -> None:
            line[index[key]] = value

        def stable(key: str, table: dict, factory) -> None:
            cell = get(key)
            if not cell:
                return
            if cell not in table:
                table[cell] = factory(cell)
            put(key, table[cell])

        if get("name"):
            put("name", NAMES[stable_index(get("name"), len(NAMES))])
        # BLZ, account number and IBAN stay row-consistent: the synthetic
        # IBAN is built from the same mapped BLZ + account as the columns.
        real_blz = get("blz") or (get("iban")[4:9] if get("iban") else "")
        real_account = get("account") or (get("iban")[11:].lstrip("0") if get("iban") else "")
        if real_blz:
            if real_blz not in blzs:
                blzs[real_blz] = PARTNER_BLZS[stable_index(real_blz, len(PARTNER_BLZS))]
            if get("blz"):
                put("blz", blzs[real_blz])
        if real_account:
            if real_account not in accounts:
                accounts[real_account] = str(stable_index(real_account, 10 ** 8))
            if get("account"):
                put("account", accounts[real_account].zfill(len(get("account"))))
        if get("iban"):
            if get("iban") not in ibans:
                ibans[get("iban")] = synth_iban(blzs.get(real_blz, OWN_BLZ),
                                                accounts.get(real_account, OWN_ACCOUNT))
            put("iban", ibans[get("iban")])
        stable("bic", bics, synth_bic)
        put("amount", synth_amount(get("amount"), row))
        stable("details", details, lambda cell: MERCHANTS[stable_index(cell, len(MERCHANTS))])
        stable("note", {}, lambda cell: NOTES[stable_index(cell, len(NOTES))])
        stable("reference", {}, lambda cell:
               f"{stable_index(cell, 10 ** 8):08d}-{stable_index(cell + 'x', 9999):04d}")
        stable("payment_ref", {}, lambda cell: f"P{stable_index(cell, 10 ** 9):09d}")
        stable("mandate", {}, lambda cell: f"MD{stable_index(cell, 10 ** 10):010d}")
        stable("creditor", {}, lambda cell: f"CR{stable_index(cell, 10 ** 10):010d}")
        own = get("own_name")
        if own and norm(own) not in GENERIC_ACCOUNT_NAMES:
            put("own_name", "Konto")
        if get("own_iban"):
            put("own_iban", own_iban)
        if get("recipient_check"):
            put("recipient_check", "Ja")
        if "registered_on" in index and get("registered_on"):
            put("registered_on", NAMES[0])
        out.append(line)
    return out


def verify(header: list[str], real: list[list[str]], out: list[list[str]]) -> None:
    def fail(message: str) -> None:
        raise SystemExit(f"ANONYMIZATION ASSERT FAILED: {message}")

    if out[0] != header:
        fail("header drift")
    if len(real) != len(out) - 1:
        fail("row count drift")
    col = {}
    for i, cell in enumerate(header):
        for key, name in COLUMNS.items():
            if norm(cell) == name:
                col[key] = i

    for number, (source, twin) in enumerate(zip(real, out[1:]), start=2):
        if len(source) != len(twin):
            fail(f"line {number}: column count drift")
        for key in ("date", "valuta", "currency"):
            if source[col[key]] != twin[col[key]]:
                fail(f"line {number}: {key} cell changed")
        real_amount, twin_amount = source[col["amount"]].strip(), twin[col["amount"]].strip()
        if real_amount.startswith("-") != twin_amount.startswith("-"):
            fail(f"line {number}: amount sign flipped")
        real_digits, _ = amount_digits(real_amount)
        twin_digits, _ = amount_digits(twin_amount)
        if real_digits != twin_digits:
            fail(f"line {number}: amount magnitude class changed")
        for i, (cell, copy) in enumerate(zip(source, twin)):
            if bool(cell.strip()) != bool(copy.strip()):
                fail(f"line {number}: column {i} fill pattern changed")
        iban = twin[col["iban"]].strip()
        if iban:
            if not re.fullmatch(r"AT\d{2}\d{5}\d{11}", iban):
                fail(f"line {number}: synthetic IBAN shape")
            digits = "".join(str(int(c, 36)) for c in iban[4:] + iban[:4])
            if int(digits) % 97 != 1:
                fail(f"line {number}: synthetic IBAN check digits")

    # Leak guards. Long identity cells (IBAN, references, mandate ids) must
    # not appear even as a substring; shorter ones only as a whole output
    # cell. Generic vocabulary is exempt (a real cell may legitimately hold
    # "Girokonto" or "Ja", and the pools reuse such words on purpose).
    exempt = {norm(cell) for cell in GENERIC_CELLS}
    exempt |= {norm(cell) for cell in set(NAMES) | set(MERCHANTS) | set(NOTES)}
    blob = "\n".join(";".join(row) for row in out)
    cells = {norm(cell) for row in out for cell in row}
    kept = {"date", "valuta", "currency", "amount"}  # kept by design, not identity
    for source in real:
        for key, i in col.items():
            if key in kept:
                continue
            cell = source[i].strip()
            if len(cell) < 5 or norm(cell) in exempt:
                continue
            if key in ("iban", "own_iban", "reference", "payment_ref",
                       "mandate", "creditor", "bic") or len(cell) >= 12:
                if cell in blob:
                    fail(f"a real {key} cell (len {len(cell)}) appears in the output")
            elif norm(cell) in cells:
                fail(f"a real {key} cell appears as an output cell")


def to_text(header: list[str], rows: list[list[str]]) -> str:
    buffer = io.StringIO()
    writer = csv.writer(buffer, delimiter=";", quotechar='"',
                        quoting=csv.QUOTE_ALL, lineterminator="\n")
    writer.writerow(header)
    writer.writerows(rows)
    return buffer.getvalue()


TR_HEADER = ["datetime", "date", "account_type", "category", "type", "asset_class", "name", "symbol",
             "shares", "price", "amount", "fee", "tax", "currency", "original_amount",
             "original_currency", "fx_rate", "description", "transaction_id", "counterparty_name",
             "counterparty_iban", "payment_reference", "mcc_code"]
LINKED_ROWS = 25          # outflows of the chosen partner that get a broker row
LINKED_COVER_EVERY = 5    # every fifth arrives 2 % short (a cover link)


def parse_amount(cell: str) -> int:
    """'-1.234,56' -> -123456 (cents)."""
    text = cell.replace(".", "").replace(",", ".")
    return round(float(text) * 100)


def linked_broker(twin_path: str, out_path: str) -> None:
    """A synthetic Trade Republic export whose deposits mirror the twin's
    outflows to one partner: the partner IBAN with the most outflows (ties:
    the smallest IBAN), its first LINKED_ROWS outflows each arriving two
    days later - exact, except every LINKED_COVER_EVERY-th 2 % short.
    Derived from the COMMITTED twin only: no real value can reach it."""
    with open(twin_path, encoding="utf-8", newline="") as handle:
        rows = list(csv.reader(handle, delimiter=";", quotechar='"'))
    header, body = rows[0], rows[1:]
    col = {norm(cell): i for i, cell in enumerate(header)}
    iban_i, amount_i, date_i = col["partner iban"], col["betrag"], col["buchungsdatum"]
    counts: dict[str, int] = {}
    for cells in body:
        if cells[iban_i] and parse_amount(cells[amount_i]) < 0:
            counts[cells[iban_i]] = counts.get(cells[iban_i], 0) + 1
    if not counts:
        raise SystemExit("twin has no outflow with a partner IBAN")
    partner = sorted(counts.items(), key=lambda kv: (-kv[1], kv[0]))[0][0]
    picked = []
    for cells in body:
        cents = parse_amount(cells[amount_i])
        if cells[iban_i] == partner and cents < 0:
            day, month, year = cells[date_i].split(".")
            picked.append((datetime.date(int(year), int(month), int(day)), -cents))
    picked.sort()
    picked = picked[:LINKED_ROWS]
    if len(picked) < LINKED_ROWS:
        raise SystemExit(f"partner has only {len(picked)} outflows, need {LINKED_ROWS}")
    out = []
    for n, (day, cents) in enumerate(picked):
        if n % LINKED_COVER_EVERY == LINKED_COVER_EVERY - 1:
            cents -= max(1, cents // 50)
        arrival = day + datetime.timedelta(days=2)
        out.append([f"{arrival.isoformat()}T09:00:00.000Z", arrival.isoformat(), "DEFAULT", "CASH",
                    "CUSTOMER_INPAYMENT", "", "", "", "", "", f"{cents / 100:.6f}", "", "", "EUR", "", "",
                    "", "Top up", f"lk{n:03d}", "", "", "", ""])
    # Asserts: the shape the core test pins.
    if sum(1 for n in range(len(out)) if n % LINKED_COVER_EVERY == LINKED_COVER_EVERY - 1) != 5:
        raise SystemExit("cover count drift")
    if any(row[18] == "" for row in out):
        raise SystemExit("missing transaction id")
    out.reverse()   # newest first, like the real export
    buffer = io.StringIO()
    writer = csv.writer(buffer, delimiter=",", quotechar='"', quoting=csv.QUOTE_ALL, lineterminator="\n")
    writer.writerow(TR_HEADER)
    writer.writerows(out)
    with open(out_path, "w", encoding="utf-8", newline="") as handle:
        handle.write(buffer.getvalue())
    print(f"ok: {len(out)} linked broker rows -> {out_path}")


def main() -> None:
    parser = argparse.ArgumentParser(description="Anonymize a giro-account CSV export")
    parser.add_argument("input", nargs="?", help="the real export (stays on this machine)")
    parser.add_argument("--utf8", help="output: UTF-8 fixture (rides git)")
    parser.add_argument("--utf16", help="output: UTF-16LE+BOM master (local)")
    parser.add_argument("--linked-from", help="the committed twin: write a linked broker export instead")
    parser.add_argument("--tr-out", help="output of --linked-from: the synthetic TR export CSV")
    args = parser.parse_args()
    if args.linked_from:
        if not args.tr_out:
            parser.error("--linked-from needs --tr-out")
        linked_broker(args.linked_from, args.tr_out)
        return
    if not (args.input and args.utf8 and args.utf16):
        parser.error("input, --utf8 and --utf16 are required")

    with open(args.input, encoding="utf-16", newline="") as handle:
        raw = handle.read()
    rows = list(csv.reader(io.StringIO(raw), delimiter=";", quotechar='"'))
    if len(rows) < 2:
        raise SystemExit("no data rows")

    # Self-check: a pass-through rewrite must reproduce the input exactly,
    # otherwise the writer settings drift from the real file's quoting.
    if to_text(rows[0], rows[1:]) != raw:
        raise SystemExit("pass-through rewrite differs from the input - quoting drift")

    header, real = rows[0], rows[1:]
    out = [header] + transform(real, header)
    verify(header, real, out)
    text = to_text(header, out[1:])
    with open(args.utf8, "w", encoding="utf-8", newline="") as handle:
        handle.write(text)
    with open(args.utf16, "w", encoding="utf-16-le", newline="") as handle:
        handle.write("\ufeff" + text)
    print(f"ok: {len(real)} rows anonymized -> {args.utf8} + {args.utf16}")


if __name__ == "__main__":
    sys.exit(main())