#!/usr/bin/env python3
"""
flexwa2biers.py - Walloon spelling -> Wisconsin Walloon (Kelly Biers) spelling,
using Philippe Boula de Mareuil's flex grapheme-to-phoneme rules (gp-wa.l).

Pipeline
--------
  your text (UTF-8)
    -> ISO-8859-1                      (done for you)
    -> gp-wa.l compiled with flex      (Walloon letters -> SAMPA phonemes)
    -> SAMPA -> Biers spelling table   (Biers & Osterhaus 2021, Appendix F)
    -> UTF-8 output

The first run compiles gp-wa.l with flex and a C compiler and caches the
program; it is rebuilt automatically whenever gp-wa.l changes.

Requirements: Python 3.8+, flex (or win_flex on Windows) and a C compiler
(cc / gcc / clang). On macOS both come with the Xcode command line tools;
on Debian/Ubuntu: sudo apt install flex gcc.

gp-wa.l may be saved either as ISO-8859-1 (as written) or as UTF-8; the
wrapper converts it to ISO-8859-1 before handing it to flex.

Usage
-----
  python3 flexwa2biers.py "C'èst l' cafè"               # convert text
  python3 flexwa2biers.py --sampa rodje londi            # also show phonemes
  python3 flexwa2biers.py -f input.txt -o output.txt     # a text file
  python3 flexwa2biers.py --csv words.csv --column feller -o out.csv
  python3 flexwa2biers.py -i                             # interactive
  python3 flexwa2biers.py --mode line -f song.txt        # whole lines (see below)
  python3 flexwa2biers.py --rules /path/to/gp-wa.l ...   # rules elsewhere

Modes
-----
  words (default)  each word goes through the rules on its own; punctuation,
                   capitals and line layout are kept.
  line             each whole line goes through the rules, so the rules that
                   look across word boundaries (liaison such as "vos" before
                   a vowel, "c'" before e/i) apply; punctuation and capitals
                   are dropped because the rules discard them.
"""

import argparse
import csv
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unicodedata
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from biers_spelling import sampa_to_biers  # noqa: E402

HERE = Path(__file__).resolve().parent
DEFAULT_RULES = HERE / "gp-wa.l"
CACHE_DIR = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "flexwa2biers"
EXE_SUFFIX = ".exe" if os.name == "nt" else ""

# gp-wa.l has no main() or yywrap(); this supplies them so libfl isn't needed.
C_STUB = r"""
int yylex(void);
int yywrap(void) { return 1; }
int main(void) { while (yylex()) ; return 0; }
"""


# ---------------------------------------------------------------------------
# Building the flex program
# ---------------------------------------------------------------------------
def read_rules(path, allow_damaged=False):
    """Return the rules as ISO-8859-1 bytes with Unix line endings."""
    raw = Path(path).read_bytes()
    raw = raw.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw                      # not UTF-8, so already ISO-8859-1
    if "\ufffd" in text:
        n = text.count("\ufffd")
        if not allow_damaged:
            sys.exit(
                f"{path} contains {n} '\ufffd' characters: its accented letters were lost\n"
                "when the file was converted to UTF-8 somewhere along the way. Use an\n"
                "original copy, or pass --allow-damaged to run with those rules disabled."
            )
        print(f"warning: {n} damaged characters in {path}; rules using them will not match",
              file=sys.stderr)
        text = text.replace("\ufffd", "\u00a4")   # ¤: never appears in Walloon text
    try:
        return text.encode("latin-1")
    except UnicodeEncodeError as e:
        sys.exit(f"{path} contains a character that ISO-8859-1 cannot hold: {e}")


def find_tool(explicit, env, names):
    if explicit:
        return explicit
    if env and os.environ.get(env):
        return os.environ[env]
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


# Extra rules added in front of gp-wa.l's own rules (flex prefers the earlier
# rule when two match the same length). Tuned on Walloon_Verbs_Transcription_
# Master; switch off with --no-patch, or add your own with --extra-rules FILE.
WISCONSIN_PATCH = r"""
e/[bcdfghjklmnpqrstvwxzBCDFGHJKLMNPQRSTVWXZ]{V}	printf("");      /* unaccented e inside a word is silent (macenè -> masnE), but not before y (inveye) */
eû	printf("y:");          /* keûse -> ky:s */
s/ch	printf("s");         /* dischurè -> disSyRE, not diSyRE */
[ -]sch	printf("%cS", yytext[0]);   /* sch at the start of a word is sh: schoûter */
de/[ -]	printf("d");      /* final -de keeps its d: prinde -> pRE~d */
[ ]après/[ ]	printf(" apREs");
[ -]dès/[ -]{V}	printf(" dEz");   /* dès is deh, not teh (the rules devoice it) */
[ -]dès/[ -]	printf(" dE");
t/[-]{V}	printf("t");           /* t before a hyphen is said: tot-à-l'eûre */
ie/[ -]	printf("i");          /* French-style spelling: Marie, bénie */
ue/[ -]	printf("y");          /* salue */
eign	printf("EJ");            /* Seigneur */
ain/{C}	printf("E~");         /* Sainte */
ain/[ -]	printf("E~");
"""


def insert_rules(src, extra):
    """Insert extra rules (ISO-8859-1 bytes) at the top of the rules section."""
    lines = src.split(b"\n")
    try:
        i = lines.index(b"%%") + 1
    except ValueError:
        sys.exit("Could not find the %% line that starts the rules in gp-wa.l")
    # skip the indented code lines and blank lines that open the section
    while i < len(lines) and (not lines[i].strip() or lines[i][:1] in (b" ", b"\t")):
        i += 1
    return b"\n".join(lines[:i] + extra.strip(b"\n").split(b"\n") + lines[i:])


def build(rules_path, flex=None, cc=None, rebuild=False, allow_damaged=False, extra=b""):
    """Compile gp-wa.l (plus any extra rules) once and return the program's path."""
    src = read_rules(rules_path, allow_damaged)
    if extra.strip():
        src = insert_rules(src, extra)
    key = hashlib.sha1(src).hexdigest()[:16]
    exe = CACHE_DIR / f"gp-wa-{key}{EXE_SUFFIX}"
    if exe.exists() and not rebuild:
        return exe

    flex = find_tool(flex, "FLEX", ["flex", "win_flex", "lex"])
    cc = find_tool(cc, "CC", ["cc", "gcc", "clang"])
    if not flex:
        sys.exit("flex was not found. Install it (apt install flex / brew install flex / "
                 "win_flex_bison on Windows) or pass --flex PATH.")
    if not cc:
        sys.exit("No C compiler was found. Install gcc or clang, or pass --cc PATH.")

    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        (td / "gp-wa.l").write_bytes(src)
        (td / "stub.c").write_text(C_STUB)
        flex_cmd = [flex, "-8", "-o", "lex.yy.c", "gp-wa.l"]
        if "win_flex" in Path(flex).name.lower():
            flex_cmd.insert(1, "--wincompat")
        for cmd in (flex_cmd,
                    [cc, "-O2", "-w", "-o", str(exe), "lex.yy.c", "stub.c"]):
            r = subprocess.run(cmd, cwd=td, capture_output=True, text=True)
            if r.returncode:
                sys.exit(f"Build step failed: {' '.join(map(str, cmd))}\n{r.stderr}")
    return exe


def run_rules(exe, items):
    """Send each item through the flex program; return one SAMPA line per item."""
    if not items:
        return []
    # One item per line, padded with spaces: many rules look for [ ] around words.
    data = "".join(" " + s + " \n" for s in items).encode("latin-1", "replace")
    r = subprocess.run([str(exe)], input=data, capture_output=True)
    if r.returncode:
        sys.exit(f"The rules program failed:\n{r.stderr.decode('latin-1')}")
    lines = r.stdout.decode("latin-1").split("\n")
    if len(lines) < len(items):
        sys.exit("The rules program returned fewer lines than it was given.")
    return lines[: len(items)]


# ---------------------------------------------------------------------------
# Text handling
# ---------------------------------------------------------------------------
# A word: letters, in.ne / on.m dots, apostrophes inside a word (s'anoyi,
# man'ci), or one trailing elision apostrophe (l' cafè).
WORD_RE = re.compile(r"(?:[^\W\d_]|(?<=[nm])\.(?=[nm])|'(?=[^\W\d_]))+'?")
# Elided clitics (c', l', dj' ...) are too short for the rules to read alone.
ELIDED = {"c": "s", "ç": "s", "l": "l", "dj": "j", "j": "j", "m": "m", "n": "n",
          "s": "s", "t": "t", "d": "d", "qu": "k", "k": "k", "v": "v", "f": "f"}


# Accents Feller doesn't use on these letters. Sources that have them
# (e.g. "prum\u00ed", "b\u00f9re", "r\u00f3se", "br\u00e1mint") mean the long vowel, so they are
# read as the circumflex, which the rules understand.
NONSTANDARD_ACCENTS = str.maketrans({
    "\u00ed": "\u00ee", "\u00ec": "\u00ee", "\u00cd": "\u00ce", "\u00cc": "\u00ce",
    "\u00f3": "\u00f4", "\u00f2": "\u00f4", "\u00d3": "\u00d4", "\u00d2": "\u00d4",
    "\u00fa": "\u00fb", "\u00f9": "\u00fb", "\u00da": "\u00db", "\u00d9": "\u00db",
    "\u00e1": "\u00e2", "\u00c1": "\u00c2",
})


def normalize(text):
    text = unicodedata.normalize("NFC", text).translate(NONSTANDARD_ACCENTS)
    return text.replace("\u2019", "'").replace("\u02bc", "'")


def match_case(src, out):
    letters = [c for c in src if c.isalpha()]
    if len(letters) > 1 and all(c.isupper() for c in letters):
        return out.upper()
    if letters and letters[0].isupper():
        return out[:1].upper() + out[1:]
    return out


# Short words in French-style spelling (que, de, se ...) that Feller writes
# as qui/ki, di, si: the rules would treat their e as silent.
SAMPA_OVERRIDES = {
    "que": "kE", "de": "dE", "se": "sE", "ce": "sE", "le": "lE", "me": "mE",
    "te": "tE", "ne": "nE", "je": "ZE", "dje": "dZE",
}


class Converter:
    def __init__(self, exe, show_sampa=False):
        self.exe = exe
        self.show_sampa = show_sampa
        self.raw = {}

    def _lookup(self, words, raw=False):
        """SAMPA for each item. raw=True keeps the spaces the rules print
        (one per space or hyphen in the input)."""
        todo = sorted({w for w in words if w not in self.raw})
        for w in [w for w in todo if w in SAMPA_OVERRIDES]:
            self.raw[w] = SAMPA_OVERRIDES[w]
        todo = [w for w in todo if w not in SAMPA_OVERRIDES]
        # qu' before a vowel is just k (qu'avons), not k + u
        feed = [re.sub(r"^qu'", "k'", w) for w in todo]
        for w, s in zip(todo, run_rules(self.exe, feed)):
            self.raw[w] = " ".join(s.split())
        return {w: (self.raw[w] if raw else self.raw[w].replace(" ", "")) for w in words}

    def words_mode(self, text):
        text = normalize(text)
        matches = list(WORD_RE.finditer(text))
        keys = []
        for m in matches:
            w = m.group(0).lower()
            keys.append(None if w.endswith("'") and w[:-1] in ELIDED else w)
        sampa = self._lookup([k for k in keys if k])
        out, pos = [], 0
        for m, k in zip(matches, keys):
            out.append(text[pos:m.start()])
            w = m.group(0)
            if k is None:
                res = ELIDED[w[:-1].lower()] + "'"
            else:
                res = sampa_to_biers(sampa[k])
                if self.show_sampa:
                    res += f" [{sampa[k]}]"
            out.append(match_case(w, res))
            pos = m.end()
        out.append(text[pos:])
        return "".join(out)

    def line_mode(self, text):
        lines = normalize(text).split("\n")
        # Punctuation would hide word ends from the rules (coméres. -> ...Es),
        # so it becomes a space; apostrophes, hyphens and in.ne dots stay.
        clean = [re.sub(r"(?![nm]\.[nm])[^\w'\- ]|\d|_", " ", l).lower() for l in lines]
        clean = [re.sub(r"(?<![nm])\.|\.(?![nm])", " ", l) for l in clean]
        sampa_lines = run_rules(self.exe, clean)
        result = []
        for s in sampa_lines:
            line = sampa_to_biers(" ".join(s.split()))
            if self.show_sampa:
                line += f"   [{s.strip()}]"
            result.append(line)
        return "\n".join(result)


def split_entry(cell):
    """Split a dictionary cell into the Walloon forms it lists.

    'cûjenè / cûre'              -> ['cûjenè', 'cûre']
    '(dis)côpè', 'b(a)lonci'     -> ['discôpè'], ['balonci']   (optional letters)
    'plope (ou poupli)'          -> ['plope', 'poupli']
    'cisète (one -)'             -> ['cisète', 'one cisète']   (- = the head word)
    'sau (fém. : one sau)'       -> ['sau', 'one sau']         (fém./masc. notes dropped)
    '... di cûr = scorion'       -> ['di cûr', 'scorion']
    """
    text = normalize(str(cell)).strip()
    # parentheses touching letters mark optional letters: keep the letters
    text = re.sub(r"\((\w+)\)(?=\w)|(?<=\w)\((\w+)\)", lambda m: m.group(1) or m.group(2), text)
    # a parenthesis at the very start is the beginning of the phrase:
    # "(ou) aumâye" -> "ou aumâye", "(… ou l') chite" -> "ou l' chite"
    lead_m = re.match(r"\(([^)]*)\)\s*(?=\S)", text)
    if lead_m:
        lead = lead_m.group(1).replace("…", " ").replace("...", " ").strip()
        text = (lead + " " if lead else "") + text[lead_m.end():]
    # "ou" (French "or") separates forms only after "(" or between two words
    seps = r"/|,|=|;|\(\s*ou\s+|\(|\)"
    if not lead_m:
        seps += r"|(?<=\S)\s+ou\s+(?=\S)"   # "ou" between forms means "or"
    parts = re.split(r"\s*(?:" + seps + r")\s*", text)
    forms, head = [], ""
    for part in parts:
        words = []
        for w in part.split():
            if w in (":", "...", "…") or re.fullmatch(r"[^\W\d_]+\.:?|[^\W\d_]+:", w):
                continue                     # notes: fém., masc.:, ...
            if w == "-":
                w = head                     # (one -) = one + the head word
            words.append(w)
        part = " ".join(words).strip(" :.-")
        if part:
            forms.append(part)
            head = head or part.split()[0]
    return forms


def entry_sampa(conv, cell):
    """SAMPA for a spreadsheet cell; the forms it lists are separated by two
    spaces, as in the verb sheet ('cûjenè / cûre' -> 'ky:ZnE  ky:R')."""
    alts = []
    for form in split_entry(cell):
        ms = list(WORD_RE.finditer(form))
        if not ms:
            continue
        words = [m.group(0).lower() for m in ms]
        got = conv._lookup(words)
        pieces, pos = [], 0
        for k, m in enumerate(ms):
            gap = form[pos:m.start()]
            if pieces:
                pieces.append("-" if "-" in gap else " ")
            s = got[words[k]]
            # a final t before a hyphen and a vowel is said (tot-à-l'eûre)
            nxt_gap = form[m.end():ms[k + 1].start()] if k + 1 < len(ms) else ""
            if (words[k].endswith("t") and not s.endswith("t") and nxt_gap.strip() == "-"
                    and re.match(r"[aeiouyàâäåèéêëîïôöûü]", words[k + 1])):
                s += "t"
            pieces.append(s)
            pos = m.end()
        alts.append("".join(pieces))
    return "  ".join(alts)


def _is_formula(v):
    return (isinstance(v, str) and v.startswith("=")) or type(v).__name__ in ("ArrayFormula", "DataTableFormula")


def fill_workbook(conv, src, dst, feller_col, sampa_col, biers_col, overwrite):
    """Fill the SAMPA and Biers columns of every sheet that has the Walloon column.

    feller_col is a column letter (e.g. "C") or text found in its header
    ("Feller" matches "Walloon (Feller)"). Output columns are found by header
    text ("sampa" matches "X_SAMPA", "biers" matches "Kelly Biers") and are
    added to the right of the table if missing. Cells holding formulas are
    replaced; cells holding typed values are kept unless overwrite is set.
    """
    try:
        import openpyxl
        from openpyxl.utils import column_index_from_string
    except ImportError:
        sys.exit("Reading .xlsx files needs openpyxl:  pip install openpyxl")
    letter = re.fullmatch(r"[A-Za-z]{1,3}", feller_col) is not None
    wb = openpyxl.load_workbook(src)
    found = False
    for ws in wb.worksheets:
        head_row = fcol = None
        for r in range(1, min(ws.max_row, 20) + 1):
            if letter:
                c = column_index_from_string(feller_col.upper())
                if str(ws.cell(r, c).value or "").strip():
                    head_row, fcol = r, c
                    break
            else:
                for cell in ws[r]:
                    if cell.value is not None and feller_col.lower() in str(cell.value).lower():
                        head_row, fcol = r, cell.column
                        break
                if head_row:
                    break
        if head_row is None:
            print(f"  {ws.title}: no '{feller_col}' column, skipped")
            continue
        found = True
        headers = {cell.column: str(cell.value).strip().lower()
                   for cell in ws[head_row] if cell.value is not None}
        last = max(headers) if headers else fcol
        out_cols = []
        for name in (sampa_col, biers_col):
            hit = [c for c, h in headers.items() if name.lower() in h and c != fcol]
            if hit:
                out_cols.append(hit[0])
            else:
                last += 1
                ws.cell(head_row, last, name)
                out_cols.append(last)
        scol, bcol = out_cols

        rows = [r for r in range(head_row + 1, ws.max_row + 1)
                if str(ws.cell(r, fcol).value or "").strip()]
        filled = kept = 0
        skipped = []
        for r in rows:
            raw = str(ws.cell(r, fcol).value).strip()
            if re.fullmatch(r"[A-Z0-9]{2,6}", raw):
                skipped.append(raw)      # abbreviations like DVD: nothing to convert
                for col in (scol, bcol):
                    if overwrite or _is_formula(ws.cell(r, col).value):
                        ws.cell(r, col).value = None
                continue
            sampa = entry_sampa(conv, raw)
            for col, value in ((scol, sampa), (bcol, sampa_to_biers(sampa))):
                cell = ws.cell(r, col)
                if cell.value not in (None, "") and not overwrite and not _is_formula(cell.value):
                    kept += 1
                    continue
                cell.value = value
                filled += 1
        # a spilled formula (e.g. =MAP(...) in the first row) leaves stale
        # values below it; clear any formula cells left in the output columns
        for col in (scol, bcol):
            for r in range(head_row + 1, ws.max_row + 1):
                if _is_formula(ws.cell(r, col).value):
                    ws.cell(r, col).value = None
        print(f"  {ws.title}: {len(rows)} words from column "
              f"{ws.cell(head_row, fcol).column_letter} ({ws.cell(head_row, fcol).value}); "
              f"filled {filled} cells in '{ws.cell(head_row, scol).value}' and "
              f"'{ws.cell(head_row, bcol).value}'"
              + (f"; kept {kept} typed values (use --overwrite to replace)" if kept else "")
              + (f"; left blank (abbreviations): {', '.join(skipped)}" if skipped else ""))
    if not found:
        sys.exit(f"No sheet in {src} has a '{feller_col}' column (set it with --column).")
    wb.save(dst)
    print(f"  saved {dst}")


TIMING_RE = re.compile(r"^\s*\d{1,2}:\d{2}(:\d{2})?[,.]\d{3}\s*-->")


def convert_subtitles(src, dst, convert):
    """Convert the text lines of an .srt/.vtt file; cue numbers, timestamp
    lines, blank lines and the WEBVTT header are copied unchanged."""
    with open(src, encoding="utf-8-sig", newline="") as fh:
        lines = fh.read().splitlines(keepends=True)
    out, n = [], 0
    for line in lines:
        body = line.rstrip("\r\n")
        end = line[len(body):]
        if (not body.strip() or body.strip().isdigit() or TIMING_RE.match(body)
                or body.startswith(("WEBVTT", "NOTE", "STYLE"))):
            out.append(line)
            continue
        out.append(convert(body) + end)
        n += 1
    with open(dst, "w", encoding="utf-8", newline="") as fh:
        fh.write("".join(out))
    return n


HEADERS = ("Feller Word", "X-SAMPA", "Kelly Biers Spelling")
WIDTHS = (20, 20, 24)   # minimum column widths; longer entries widen the table


def table_row(conv, entry):
    """(Feller, X-SAMPA, Biers) for one command-line entry (may be several words)."""
    words = [m.group(0).lower() for m in WORD_RE.finditer(normalize(entry))]
    sampa = conv._lookup(words)
    return entry, " ".join(sampa[w] for w in words), conv.words_mode(entry)


def print_table(rows, header=True, header_only=False):
    widths = [max([w, len(h)] + [len(r[i]) for r in rows])
              for i, (w, h) in enumerate(zip(WIDTHS, HEADERS))]
    fmt = lambda cells: " | ".join(c.ljust(w) for c, w in zip(cells, widths)).rstrip()
    if header or header_only:
        print(fmt(HEADERS))
        print("-" * (sum(widths) + 3 * (len(widths) - 1)))
    for r in rows:
        print(fmt(r))


# ---------------------------------------------------------------------------
# Command line
# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(
        description="Walloon -> Wisconsin Walloon (Biers) spelling via the gp-wa.l flex rules")
    ap.add_argument("text", nargs="*", help="text to convert")
    ap.add_argument("-f", "--file", help="convert a UTF-8 text file")
    ap.add_argument("-o", "--output", help="write the result to this file")
    ap.add_argument("-i", "--interactive", action="store_true", help="convert line by line as you type")
    ap.add_argument("--csv", help="CSV file to convert (adds 'sampa' and 'biers' columns)")
    ap.add_argument("--column", default="feller", help="column with the Walloon words: a CSV header, or for --xlsx a letter (C) or text in the header (Feller)")
    ap.add_argument("--mode", choices=["words", "line"], default="words", help="see 'Modes' in the help text")
    ap.add_argument("--sampa", action="store_true", help="also show the phonemes from the rules")
    ap.add_argument("--check", metavar="SHEET", help="score the rules against a .xlsx/.csv with Feller, X_Sampa, Biers")
    ap.add_argument("--srt", nargs="+", metavar="FILE",
                    help="convert subtitle files (.srt/.vtt), keeping numbers and timestamps (saved as NAME_biers.srt)")
    ap.add_argument("--xlsx", nargs="+", metavar="FILE",
                    help="fill the X_Sampa and Biers columns of these spreadsheets (saved as NAME_biers.xlsx)")
    ap.add_argument("--sampa-column", default="X_Sampa", help="header of the SAMPA column; any header containing it matches (default X_Sampa)")
    ap.add_argument("--biers-column", default="Biers", help="header of the Biers column; any header containing it matches (default Biers)")
    ap.add_argument("--overwrite", action="store_true", help="replace values already in those columns")
    ap.add_argument("--plain", action="store_true",
                    help="print just the converted text instead of the Feller / X-SAMPA / Biers table")
    ap.add_argument("--no-patch", action="store_true",
                    help="use gp-wa.l exactly as written, without the Wisconsin rule patch")
    ap.add_argument("--extra-rules", metavar="FILE",
                    help="more flex rules (ISO-8859-1 or UTF-8) to put in front of gp-wa.l's own")
    ap.add_argument("--rules", default=str(DEFAULT_RULES), help="path to gp-wa.l (default: next to this script)")
    ap.add_argument("--flex", help="path to flex")
    ap.add_argument("--cc", help="path to the C compiler")
    ap.add_argument("--rebuild", action="store_true", help="recompile the rules even if cached")
    ap.add_argument("--allow-damaged", action="store_true", help="run even if gp-wa.l has lost characters")
    a = ap.parse_args()

    if not Path(a.rules).exists():
        sys.exit(f"Rules file not found: {a.rules} (put gp-wa.l next to this script or use --rules)")
    extra = b"" if a.no_patch else WISCONSIN_PATCH.encode("latin-1")
    if a.extra_rules:
        raw = Path(a.extra_rules).read_bytes().replace(b"\r\n", b"\n")
        try:
            raw = raw.decode("utf-8").encode("latin-1")
        except UnicodeDecodeError:
            pass
        extra += b"\n" + raw
    exe = build(a.rules, a.flex, a.cc, a.rebuild, a.allow_damaged, extra)
    conv = Converter(exe, a.sampa)
    convert = conv.line_mode if a.mode == "line" else conv.words_mode

    if a.check:
        from feller2biers import check
        def to_sampa(words):
            ws = [normalize(w).lower() for w in words.split()]
            got = conv._lookup(ws)
            return " ".join(got[w] for w in ws)
        check(a.check, to_sampa)
        return

    if a.srt:
        if a.output and len(a.srt) > 1:
            sys.exit("-o can only be used with one subtitle file")
        for src in a.srt:
            src = Path(src)
            dst = Path(a.output) if a.output else src.with_name(src.stem + "_biers" + src.suffix)
            n = convert_subtitles(src, dst, convert)
            print(f"{src.name}: {n} text lines converted, timing kept; saved {dst}")
        return

    if a.xlsx:
        if a.output and len(a.xlsx) > 1:
            sys.exit("-o can only be used with one spreadsheet; without it each file is "
                     "saved next to the original as NAME_biers.xlsx")
        col = a.column
        for src in a.xlsx:
            src = Path(src)
            dst = Path(a.output) if a.output else src.with_name(src.stem + "_biers.xlsx")
            print(src.name)
            fill_workbook(conv, src, dst, col, a.sampa_column, a.biers_column, a.overwrite)
        return

    if a.csv:
        with open(a.csv, newline="", encoding="utf-8-sig") as fh:
            reader = csv.DictReader(fh)
            if a.column not in (reader.fieldnames or []):
                sys.exit(f"Column '{a.column}' not found. Columns: {reader.fieldnames}")
            fields = list(reader.fieldnames) + ["sampa", "biers"]
            rows = list(reader)
        keys = [normalize(r[a.column] or "").strip().lower() for r in rows]
        sampa = conv._lookup(keys)
        out = open(a.output, "w", newline="", encoding="utf-8") if a.output else sys.stdout
        w = csv.DictWriter(out, fieldnames=fields)
        w.writeheader()
        for r, k in zip(rows, keys):
            r["sampa"] = sampa[k]
            r["biers"] = convert(r[a.column] or "")
            w.writerow(r)
        if a.output:
            out.close()
        return

    if a.interactive:
        print("Type Walloon words; Ctrl-D (Ctrl-Z on Windows) to quit.")
        if a.plain:
            for line in sys.stdin:
                print("  " + convert(line.rstrip("\n")))
        else:
            print_table([], header_only=True)
            for line in sys.stdin:
                if line.strip():
                    print_table([table_row(conv, line.strip())], header=False)
        return

    if a.text and not a.plain and not a.file:
        rows = [table_row(conv, t) for t in a.text if t.strip()]
        print_table(rows)
        return

    if a.file:
        src = Path(a.file).read_text(encoding="utf-8")
    elif a.text:
        src = " ".join(a.text)
    else:
        src = sys.stdin.read()
    result = convert(src.rstrip("\n"))
    if a.output:
        Path(a.output).write_text(result + "\n", encoding="utf-8")
    else:
        sys.stdout.write(result + "\n")


if __name__ == "__main__":
    main()
