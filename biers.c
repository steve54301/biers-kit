/*
 * biers.c - Walloon (Feller / Namur spelling) -> Wisconsin Walloon in Kelly
 *           Biers' English-based spelling.  One self-contained program.
 *
 * Pipeline:  text -> Philippe Boula de Mareuil's gp-wa flex rules (compiled
 *            in, see build.py) -> X-SAMPA -> Biers spelling table.
 *
 * Spelling table: tuned on Walloon_Verbs_Transcription_Master and the
 * Biers & Osterhaus (2021) paper, "Notes from the Field: Wisconsin Walloon
 * Documentation and Orthography".
 *
 * This is a C port of flexwa2biers.py + biers_spelling.py.  Spreadsheets in
 * .xlsx form are not read directly; save them as CSV (UTF-8) first.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

#define VERSION "1.0"

/* ======================================================================
 * Small utilities
 * ==================================================================== */
static void die(const char *fmt, ...);

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) die("out of memory");
    return p;
}
static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = (char *)xmalloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}
static char *xstrndup(const char *s, size_t n) {
    char *p = (char *)xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

typedef struct { char *s; size_t n, cap; } Buf;

static void b_reserve(Buf *b, size_t add) {
    if (b->n + add + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 64;
        while (c < b->n + add + 1) c *= 2;
        b->s = (char *)xrealloc(b->s, c);
        b->cap = c;
    }
}
static void b_add(Buf *b, const char *s, size_t n) {
    b_reserve(b, n);
    if (n) memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void b_adds(Buf *b, const char *s) { b_add(b, s, strlen(s)); }
static void b_addc(Buf *b, char c) { b_add(b, &c, 1); }
static const char *b_str(Buf *b) { b_reserve(b, 0); b->s[b->n] = 0; return b->s; }
static void b_clear(Buf *b) { b->n = 0; if (b->s) b->s[0] = 0; }
static void b_free(Buf *b) { free(b->s); b->s = NULL; b->n = b->cap = 0; }

/* ---------------- UTF-8 ---------------- */
/* Decode one code point; invalid bytes come back as themselves (length 1). */
static int u8_decode(const char *p_, size_t n, uint32_t *cp) {
    const unsigned char *p = (const unsigned char *)p_;
    if (n == 0) { *cp = 0; return 0; }
    unsigned c = p[0];
    if (c < 0x80) { *cp = c; return 1; }
    if (c >= 0xC2 && c <= 0xDF && n >= 2 && (p[1] & 0xC0) == 0x80) {
        *cp = ((c & 0x1F) << 6) | (p[1] & 0x3F); return 2;
    }
    if (c >= 0xE0 && c <= 0xEF && n >= 3 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        uint32_t v = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        if (v >= 0x800 && !(v >= 0xD800 && v <= 0xDFFF)) { *cp = v; return 3; }
    }
    if (c >= 0xF0 && c <= 0xF4 && n >= 4 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
        (p[3] & 0xC0) == 0x80) {
        uint32_t v = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        if (v >= 0x10000 && v <= 0x10FFFF) { *cp = v; return 4; }
    }
    *cp = c;
    return 1;
}
static int u8_valid(const char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        int l = u8_decode(s + i, n - i, &cp);
        if (c >= 0x80 && l == 1) return 0;
        i += l;
    }
    return 1;
}
static void u8_put(Buf *b, uint32_t c) {
    char t[4];
    if (c < 0x80) { b_addc(b, (char)c); return; }
    if (c < 0x800) { t[0] = (char)(0xC0 | (c >> 6)); t[1] = (char)(0x80 | (c & 0x3F)); b_add(b, t, 2); return; }
    if (c < 0x10000) {
        t[0] = (char)(0xE0 | (c >> 12)); t[1] = (char)(0x80 | ((c >> 6) & 0x3F)); t[2] = (char)(0x80 | (c & 0x3F));
        b_add(b, t, 3); return;
    }
    t[0] = (char)(0xF0 | (c >> 18)); t[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    t[2] = (char)(0x80 | ((c >> 6) & 0x3F)); t[3] = (char)(0x80 | (c & 0x3F));
    b_add(b, t, 4);
}
static size_t u8_count(const char *s) {
    size_t n = 0, i = 0, len = strlen(s);
    while (i < len) { uint32_t cp; i += u8_decode(s + i, len - i, &cp); n++; }
    return n;
}

/* If the data is not valid UTF-8 treat it as Windows-1252 and convert. */
static char *to_utf8(const char *s, size_t n, size_t *outn) {
    static const uint16_t cp1252[32] = {
        0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178};
    Buf b = {0};
    if (u8_valid(s, n)) { b_add(&b, s, n); }
    else {
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)s[i];
            u8_put(&b, (c >= 0x80 && c < 0xA0) ? cp1252[c - 0x80] : c);
        }
    }
    if (outn) *outn = b.n;
    b_str(&b);
    return b.s;
}

/* ---------------- character classes (Latin-focused) ---------------- */
static int is_letter(uint32_t c) {
    if (c < 128) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (c == 0xAA || c == 0xB5 || c == 0xBA) return 1;
    if (c >= 0xC0 && c <= 0x24F) return c != 0xD7 && c != 0xF7;
    if (c >= 0x370 && c <= 0x52F) return 1;
    return 0;
}
static int is_digit_cp(uint32_t c) { return c >= '0' && c <= '9'; }
static int is_upper_cp(uint32_t c) {
    if (c < 128) return c >= 'A' && c <= 'Z';
    if (c >= 0xC0 && c <= 0xDE) return c != 0xD7;
    if (c >= 0x100 && c <= 0x137) return (c & 1) == 0;
    if (c >= 0x139 && c <= 0x148) return (c & 1) == 1;
    if (c >= 0x14A && c <= 0x177) return (c & 1) == 0;
    if (c == 0x178) return 1;
    if (c >= 0x179 && c <= 0x17E) return (c & 1) == 1;
    return 0;
}
static uint32_t to_lower_cp(uint32_t c) {
    if (c < 128) return (c >= 'A' && c <= 'Z') ? c + 32 : c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c == 0x178) return 0xFF;
    if (is_upper_cp(c) && c >= 0x100 && c <= 0x17E) return c + 1;
    return c;
}
static int is_space_c(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }

static char *lower_utf8(const char *s, size_t n) {
    Buf b = {0};
    size_t i = 0;
    while (i < n) { uint32_t cp; i += u8_decode(s + i, n - i, &cp); u8_put(&b, to_lower_cp(cp)); }
    b_str(&b);
    return b.s;
}

/* ======================================================================
 * Text normalisation (composition of accents, Feller-style accents)
 * ==================================================================== */
static uint32_t pick(uint32_t base, const char *bases, const uint32_t *res) {
    for (int i = 0; bases[i]; i++) if ((uint32_t)(unsigned char)bases[i] == base) return res[i];
    return 0;
}
static uint32_t compose(uint32_t base, uint32_t mark) {
    static const uint32_t gr[] = {0xC0, 0xC8, 0xCC, 0xD2, 0xD9, 0xE0, 0xE8, 0xEC, 0xF2, 0xF9};
    static const uint32_t ac[] = {0xC1, 0xC9, 0xCD, 0xD3, 0xDA, 0xDD, 0xE1, 0xE9, 0xED, 0xF3, 0xFA, 0xFD};
    static const uint32_t ci[] = {0xC2, 0xCA, 0xCE, 0xD4, 0xDB, 0xE2, 0xEA, 0xEE, 0xF4, 0xFB};
    static const uint32_t di[] = {0xC4, 0xCB, 0xCF, 0xD6, 0xDC, 0xE4, 0xEB, 0xEF, 0xF6, 0xFC, 0xFF};
    static const uint32_t ti[] = {0xC3, 0xD1, 0xD5, 0xE3, 0xF1, 0xF5};
    switch (mark) {
    case 0x300: return pick(base, "AEIOUaeiou", gr);
    case 0x301: return pick(base, "AEIOUYaeiouy", ac);
    case 0x302: return pick(base, "AEIOUaeiou", ci);
    case 0x308: return pick(base, "AEIOUaeiouy", di);
    case 0x303: return pick(base, "ANOano", ti);
    case 0x30A: return base == 'A' ? 0xC5 : base == 'a' ? 0xE5 : 0;
    case 0x327: return base == 'C' ? 0xC7 : base == 'c' ? 0xE7 : 0;
    }
    return 0;
}
/* Accents Feller does not use mean the circumflex (long vowel) in sources
 * such as "Mes mille premiers mots": prumí, bùre, róse, brámint. */
static uint32_t nonstd_accent(uint32_t c) {
    switch (c) {
    case 0xED: case 0xEC: return 0xEE;
    case 0xCD: case 0xCC: return 0xCE;
    case 0xF3: case 0xF2: return 0xF4;
    case 0xD3: case 0xD2: return 0xD4;
    case 0xFA: case 0xF9: return 0xFB;
    case 0xDA: case 0xD9: return 0xDB;
    case 0xE1: return 0xE2;
    case 0xC1: return 0xC2;
    }
    return c;
}
static char *normalize(const char *in) {
    Buf b = {0};
    size_t n = strlen(in), i = 0;
    while (i < n) {
        uint32_t cp, nx;
        int l = u8_decode(in + i, n - i, &cp);
        i += l;
        if (i < n) {
            int l2 = u8_decode(in + i, n - i, &nx);
            uint32_t c = compose(cp, nx);
            if (c) { cp = c; i += l2; }
        }
        cp = nonstd_accent(cp);
        if (cp == 0x2019 || cp == 0x2BC) cp = '\'';
        u8_put(&b, cp);
    }
    b_str(&b);
    return b.s;
}

/* ======================================================================
 * Platform I/O: UTF-8 in and out, console-aware on Windows
 * ==================================================================== */
#ifdef _WIN32
static HANDLE h_in, h_out, h_err;
static int in_console, out_console, err_console;

static wchar_t *to_wide(const char *s, int n, int *outn) {
    int wn = MultiByteToWideChar(CP_UTF8, 0, s, n, NULL, 0);
    wchar_t *w = (wchar_t *)xmalloc(sizeof(wchar_t) * (wn + 1));
    MultiByteToWideChar(CP_UTF8, 0, s, n, w, wn);
    w[wn] = 0;
    if (outn) *outn = wn;
    return w;
}
static char *from_wide(const wchar_t *w, int n, int *outn) {
    int un = WideCharToMultiByte(CP_UTF8, 0, w, n, NULL, 0, NULL, NULL);
    char *s = (char *)xmalloc(un + 1);
    WideCharToMultiByte(CP_UTF8, 0, w, n, s, un, NULL, NULL);
    s[un] = 0;
    if (outn) *outn = un;
    return s;
}
static void io_init(void) {
    DWORD m;
    h_in = GetStdHandle(STD_INPUT_HANDLE);
    h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    h_err = GetStdHandle(STD_ERROR_HANDLE);
    in_console = GetConsoleMode(h_in, &m) != 0;
    out_console = GetConsoleMode(h_out, &m) != 0;
    err_console = GetConsoleMode(h_err, &m) != 0;
}
static void emit(int fd, const char *s, size_t n) {
    HANDLE h = fd == 1 ? h_out : h_err;
    int con = fd == 1 ? out_console : err_console;
    DWORD wr;
    if (!n) return;
    if (con) {
        int wn;
        wchar_t *w = to_wide(s, (int)n, &wn);
        WriteConsoleW(h, w, wn, &wr, NULL);
        free(w);
    } else {
        size_t done = 0;
        while (done < n) {
            if (!WriteFile(h, s + done, (DWORD)(n - done), &wr, NULL) || wr == 0) break;
            done += wr;
        }
    }
}
static int stdin_is_tty(void) { return in_console; }
static int raw_read(unsigned char *buf, size_t n) {
    DWORD got = 0;
    if (!ReadFile(h_in, buf, (DWORD)n, &got, NULL)) return 0;
    return (int)got;
}
static FILE *fopen_utf8(const char *path, const char *mode) {
    wchar_t *wp = to_wide(path, -1, NULL), *wm = to_wide(mode, -1, NULL);
    FILE *f = _wfopen(wp, wm);
    free(wp); free(wm);
    return f;
}
#else
static void io_init(void) {}
static void emit(int fd, const char *s, size_t n) { if (n) fwrite(s, 1, n, fd == 1 ? stdout : stderr); }
static int stdin_is_tty(void) { return isatty(0); }
static int raw_read(unsigned char *buf, size_t n) { return (int)read(0, buf, n); }
static FILE *fopen_utf8(const char *path, const char *mode) { return fopen(path, mode); }
#endif

static void out_s(const char *s) { emit(1, s, strlen(s)); }
static void die(const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    emit(2, "biers: ", 7);
    emit(2, tmp, strlen(tmp));
    emit(2, "\n", 1);
    exit(1);
}

static char *read_file(const char *path, size_t *n) {
    FILE *f = fopen_utf8(path, "rb");
    Buf b = {0};
    char tmp[65536];
    size_t got;
    if (!f) die("cannot open %s", path);
    while ((got = fread(tmp, 1, sizeof tmp, f)) > 0) b_add(&b, tmp, got);
    fclose(f);
    b_str(&b);
    *n = b.n;
    return b.s;
}
static void write_file(const char *path, const char *s, size_t n) {
    FILE *f = fopen_utf8(path, "wb");
    if (!f) die("cannot write %s", path);
    if (n && fwrite(s, 1, n, f) != n) die("write error on %s", path);
    fclose(f);
}

/* Line-by-line / whole stdin, UTF-8 */
static unsigned char ibuf[65536];
static size_t ipos = 0, ilen = 0;
static int in_eof = 0;
static int fill_in(void) {
    if (in_eof) return 0;
    int n = raw_read(ibuf, sizeof ibuf);
    if (n <= 0) { in_eof = 1; return 0; }
    ipos = 0; ilen = (size_t)n;
    return 1;
}
/* returns 0 at EOF; line includes its terminator */
static int read_line(Buf *line) {
    b_clear(line);
#ifdef _WIN32
    if (in_console) {
        wchar_t wb[2048];
        DWORD got = 0;
        if (!ReadConsoleW(h_in, wb, 2047, &got, NULL) || got == 0) return 0;
        if (wb[0] == 0x1A) return 0;
        int un;
        char *u = from_wide(wb, (int)got, &un);
        b_add(line, u, (size_t)un);
        free(u);
        return 1;
    }
#endif
    for (;;) {
        if (ipos >= ilen && !fill_in()) return line->n > 0;
        unsigned char c = ibuf[ipos++];
        b_addc(line, (char)c);
        if (c == '\n') return 1;
    }
}
static char *read_all_stdin(size_t *n) {
    Buf b = {0};
    for (;;) {
        if (ipos >= ilen && !fill_in()) break;
        b_add(&b, (const char *)ibuf + ipos, ilen - ipos);
        ipos = ilen;
    }
    b_str(&b);
    *n = b.n;
    return b.s;
}

/* ======================================================================
 * The flex scanner (gp-wa.l, compiled in) - output is captured
 * ==================================================================== */
static Buf cap;

int wa_printf(const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return n;
    if ((size_t)n >= sizeof tmp) n = (int)sizeof tmp - 1;
    b_add(&cap, tmp, (size_t)n);
    return n;
}
void wa_write(const char *s, int n) { b_add(&cap, s, (size_t)n); }

#ifdef FAKE_RULES
/* Deterministic stand-in scanner for testing the plumbing without gp-wa.l. */
int wa_scan(const char *in, int len) {
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        switch (c) {
        case ' ': case '-': b_addc(&cap, ' '); break;
        case '\n': b_addc(&cap, '\n'); break;
        case 0xE9: b_adds(&cap, "e"); break;
        case 0xE8: b_adds(&cap, "E"); break;
        case 0xEA: b_adds(&cap, "E:"); break;
        case 0xE2: b_adds(&cap, "O:"); break;
        case 0xF4: b_adds(&cap, "o:"); break;
        case 0xFB: b_adds(&cap, "y:"); break;
        case 0xEE: b_adds(&cap, "i:"); break;
        case 0xE0: b_adds(&cap, "a"); break;
        case 0xE7: b_adds(&cap, "s"); break;
        default: if (c >= 'a' && c <= 'z') b_addc(&cap, (char)c);
        }
    }
    return 0;
}
#else
extern int wa_scan(const char *in, int len);
#endif

/* Run the rules on one UTF-8 string; result is the scanner's raw output
 * (without the trailing newline), whitespace-collapsed when collapse != 0. */
static char *run_rules(const char *utf8, int collapse) {
    Buf feed = {0};
    size_t n = strlen(utf8), i = 0;
    b_addc(&feed, ' ');
    while (i < n) {
        uint32_t cp;
        i += u8_decode(utf8 + i, n - i, &cp);
        b_addc(&feed, cp <= 0xFF ? (char)cp : '?');
    }
    b_adds(&feed, " \n");
    b_clear(&cap);
    wa_scan(feed.s, (int)feed.n);
    b_free(&feed);
    b_str(&cap);
    Buf out = {0};
    size_t k = 0, e = cap.n;
    for (size_t j = 0; j < cap.n; j++) if (cap.s[j] == '\n') { e = j; break; }
    if (collapse) {
        int pend = 0;
        while (k < e) {
            char c = cap.s[k++];
            if (is_space_c(c)) { pend = out.n > 0; continue; }
            if (pend) { b_addc(&out, ' '); pend = 0; }
            b_addc(&out, c);
        }
    } else {
        b_add(&out, cap.s, e);
    }
    b_str(&out);
    return out.s;
}

/* ---- per-word cache with Wisconsin overrides ---- */
typedef struct Ent { char *key, *raw, *nospace; struct Ent *next; } Ent;
static Ent *buckets[4096];

static unsigned hash_s(const char *s) {
    unsigned h = 5381;
    while (*s) h = h * 33 + (unsigned char)*s++;
    return h & 4095;
}
/* Short words in French-style spelling that the rules would otherwise drop. */
static const char *OVERRIDES[][2] = {
    {"que", "kE"}, {"de", "dE"}, {"se", "sE"}, {"ce", "sE"}, {"le", "lE"},
    {"me", "mE"}, {"te", "tE"}, {"ne", "nE"}, {"je", "ZE"}, {"dje", "dZE"}};

static const Ent *lookup_word(const char *lw /* lowercase, UTF-8 */) {
    unsigned h = hash_s(lw);
    for (Ent *e = buckets[h]; e; e = e->next) if (!strcmp(e->key, lw)) return e;
    Ent *e = (Ent *)xmalloc(sizeof *e);
    e->key = xstrdup(lw);
    const char *ov = NULL;
    for (size_t i = 0; i < sizeof OVERRIDES / sizeof OVERRIDES[0]; i++)
        if (!strcmp(lw, OVERRIDES[i][0])) ov = OVERRIDES[i][1];
    if (ov) e->raw = xstrdup(ov);
    else {
        char *feed = NULL;
        if (!strncmp(lw, "qu'", 3)) {                 /* qu'avons -> k'avons */
            size_t n = strlen(lw);
            feed = (char *)xmalloc(n + 1);
            feed[0] = 'k';
            memcpy(feed + 1, lw + 2, n - 2 + 1);
        }
        e->raw = run_rules(feed ? feed : lw, 1);
        free(feed);
    }
    Buf ns = {0};
    for (const char *p = e->raw; *p; p++) if (*p != ' ') b_addc(&ns, *p);
    b_str(&ns);
    e->nospace = ns.s;
    e->next = buckets[h];
    buckets[h] = e;
    return e;
}

/* ======================================================================
 * SAMPA -> Biers spelling  (port of biers_spelling.py)
 * ==================================================================== */
typedef struct { const char *key, *g; int vowel; } Sym;
static const Sym SYMS[] = {
    {"a~", "aunh", 1}, {"E~", "anh", 1}, {"e~", "eynh", 1}, {"o~", "onh", 1}, {"9~", "unh", 1},
    {"a:", "ah", 1}, {"E:", "eh", 1}, {"e:", "ey", 1}, {"i:", "ee", 1}, {"y:", "Y", 1},
    {"O:", "oh", 1}, {"o:", "au", 1}, {"u:", "oo", 1}, {"2:", "euh", 1}, {"9:", "euh", 1},
    {"tS", "ch", 0}, {"dZ", "j", 0},
    {"a", "ah", 1}, {"E", "eh", 1}, {"e", "ey", 1}, {"i", "ee", 1}, {"y", "Y", 1},
    {"O", "oh", 1}, {"o", "au", 1}, {"u", "oo", 1}, {"2", "euh", 1}, {"9", "euh", 1}, {"@", "eh", 1},
    {"S", "sh", 0}, {"Z", "jh", 0}, {"J", "ny", 0}, {"N", "ng", 0}, {"C", "sh", 0}, {"x", "sh", 0},
    {"R", "r", 0}, {"r", "r", 0}, {"j", "y", 0}, {"w", "w", 0}, {"H", "w", 0},
    {"b", "b", 0}, {"d", "d", 0}, {"f", "f", 0}, {"g", "g", 0}, {"h", "h", 0}, {"k", "k", 0},
    {"l", "l", 0}, {"m", "m", 0}, {"n", "n", 0}, {"p", "p", 0}, {"s", "s", 0}, {"t", "t", 0},
    {"v", "v", 0}, {"z", "z", 0}};
#define NSYMS ((int)(sizeof SYMS / sizeof SYMS[0]))

static int is_nasal_sym(const Sym *s) { return s->key[1] == '~'; }

static void spell_word(const char *w, size_t wl, Buf *out) {
    int *ph = (int *)xmalloc(sizeof(int) * (wl + 1));
    int n = 0;
    size_t i = 0;
    while (i < wl) {
        int hit = -1;
        for (int k = 0; k < NSYMS; k++) {
            size_t kl = strlen(SYMS[k].key);
            if (i + kl <= wl && !strncmp(w + i, SYMS[k].key, kl)) { hit = k; i += kl; break; }
        }
        if (hit < 0) { i++; continue; }              /* stray characters: skip */
        ph[n++] = hit;
    }
    const char *last = NULL;                         /* last grapheme appended */
    for (int p = 0; p < n;) {
        const Sym *s = &SYMS[ph[p]];
        const char *g = s->g;
        if (!strcmp(g, "Y")) {
            /* y + exactly one final consonant -> u C e  (lure, kusse) */
            if (p == n - 2 && !SYMS[ph[n - 1]].vowel) {
                const char *c = SYMS[ph[n - 1]].g;
                b_adds(out, "u");
                b_adds(out, !strcmp(c, "s") ? "ss" : c);
                b_adds(out, "e");
                break;
            }
            g = "i";
        } else if (is_nasal_sym(s) && p == n - 2 && !strcmp(SYMS[ph[n - 1]].key, "n")) {
            /* nasal vowel + final n is written without the h (samwan) */
            b_add(out, g, strlen(g) - 1);
            break;
        } else if (!strcmp(s->key, "j") && last && last[0] && last[strlen(last) - 1] == 'y') {
            g = "";                                  /* -eye: ey, not eyy */
        } else if (p > 0 && ph[p] == ph[p - 1] && !s->vowel && strcmp(s->key, "n")) {
            g = "";                                  /* doubled consonant, except nn */
        } else if (!strcmp(s->key, "tS") && p == n - 1) {
            g = "tch";                               /* final ch is written tch */
        }
        b_adds(out, g);
        last = g;
        p++;
    }
    free(ph);
}

/* Spaces and hyphens between words are kept. */
static void sampa_to_biers(const char *s, Buf *out) {
    size_t n = strlen(s), i = 0;
    while (i < n) {
        if (is_space_c(s[i]) || s[i] == '-') { b_addc(out, s[i++]); continue; }
        size_t j = i;
        while (j < n && !is_space_c(s[j]) && s[j] != '-') j++;
        spell_word(s + i, j - i, out);
        i = j;
    }
}
static char *biers_of(const char *sampa) {
    Buf b = {0};
    sampa_to_biers(sampa, &b);
    b_str(&b);
    return b.s;
}

/* ======================================================================
 * Words in running text
 * ==================================================================== */
/* One unit of a word at byte i: a letter, an n./m. dot (in.ne), or an
 * apostrophe before a letter.  Returns its length, 0 if none. */
static size_t unit_at(const char *t, size_t n, size_t i) {
    uint32_t cp;
    int l = u8_decode(t + i, n - i, &cp);
    if (is_letter(cp)) return (size_t)l;
    if (cp == '.')
        return (i > 0 && (t[i - 1] == 'n' || t[i - 1] == 'm') && i + 1 < n &&
                (t[i + 1] == 'n' || t[i + 1] == 'm')) ? 1 : 0;
    if (cp == '\'' && i + 1 < n) {
        uint32_t nx;
        u8_decode(t + i + 1, n - i - 1, &nx);
        return is_letter(nx) ? 1 : 0;
    }
    return 0;
}
static int find_word(const char *t, size_t n, size_t from, size_t *ws, size_t *we) {
    size_t i = from;
    while (i < n) {
        size_t e = i, l;
        while (e < n && (l = unit_at(t, n, e)) > 0) e += l;
        if (e > i) {
            if (e < n && t[e] == '\'') e++;
            *ws = i; *we = e;
            return 1;
        }
        uint32_t cp;
        i += u8_decode(t + i, n - i, &cp);
    }
    return 0;
}

static const char *elided(const char *lw, size_t n) {            /* lw without its ' */
    static const char *K[][2] = {{"c", "s"}, {"\xC3\xA7", "s"}, {"l", "l"}, {"dj", "j"}, {"j", "j"}, {"m", "m"},
                                 {"n", "n"}, {"s", "s"}, {"t", "t"}, {"d", "d"}, {"qu", "k"}, {"k", "k"},
                                 {"v", "v"}, {"f", "f"}};
    for (size_t i = 0; i < sizeof K / sizeof K[0]; i++)
        if (strlen(K[i][0]) == n && !strncmp(K[i][0], lw, n)) return K[i][1];
    return NULL;
}

/* Capitalisation of the source word carries over to the result. */
static void match_case(const char *src, size_t sn, const char *res, Buf *out) {
    size_t i = 0;
    int letters = 0, all_upper = 1, first_upper = 0;
    while (i < sn) {
        uint32_t cp;
        i += u8_decode(src + i, sn - i, &cp);
        if (!is_letter(cp)) continue;
        if (letters == 0) first_upper = is_upper_cp(cp);
        if (!is_upper_cp(cp)) all_upper = 0;
        letters++;
    }
    for (size_t k = 0; res[k]; k++) {
        char c = res[k];
        if (letters > 1 && all_upper) c = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
        else if (letters > 0 && first_upper && k == 0) c = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
        b_addc(out, c);
    }
}

static int opt_sampa = 0, opt_plain = 0, opt_line = 0;

static void words_mode(const char *text_in, Buf *out) {
    char *text = normalize(text_in);
    size_t n = strlen(text), pos = 0, ws, we;
    while (find_word(text, n, pos, &ws, &we)) {
        b_add(out, text + pos, ws - pos);
        char *lw = lower_utf8(text + ws, we - ws);
        size_t ln = strlen(lw);
        const char *el = (ln > 1 && lw[ln - 1] == '\'') ? elided(lw, ln - 1) : NULL;
        Buf res = {0};
        if (el) { b_adds(&res, el); b_addc(&res, '\''); }
        else {
            const Ent *e = lookup_word(lw);
            char *bw = biers_of(e->nospace);
            b_adds(&res, bw);
            free(bw);
            if (opt_sampa) { b_adds(&res, " ["); b_adds(&res, e->nospace); b_addc(&res, ']'); }
        }
        match_case(text + ws, we - ws, b_str(&res), out);
        b_free(&res);
        free(lw);
        pos = we;
    }
    b_add(out, text + pos, n - pos);
    free(text);
}

/* Whole lines through the rules at once, so liaison across word boundaries
 * applies.  Punctuation and capitals are dropped. */
static void line_mode_one(const char *line_in, Buf *out) {
    char *text = normalize(line_in);
    size_t n = strlen(text), i = 0;
    Buf clean = {0};
    while (i < n) {
        uint32_t cp, nx = 0;
        int l = u8_decode(text + i, n - i, &cp);
        if (i + l < n) u8_decode(text + i + l, n - i - l, &nx);
        i += l;
        if (is_letter(cp)) u8_put(&clean, to_lower_cp(cp));
        else if (cp == '\'' || cp == '-' || cp == ' ') b_addc(&clean, (char)cp);
        else if (cp == '.' && clean.n > 0 && (clean.s[clean.n - 1] == 'n' || clean.s[clean.n - 1] == 'm') &&
                 (to_lower_cp(nx) == 'n' || to_lower_cp(nx) == 'm'))
            b_addc(&clean, '.');
        else b_addc(&clean, ' ');
    }
    char *raw = run_rules(b_str(&clean), 0);
    Buf coll = {0};
    int pend = 0;
    for (const char *p = raw; *p; p++) {
        if (is_space_c(*p)) { pend = coll.n > 0; continue; }
        if (pend) { b_addc(&coll, ' '); pend = 0; }
        b_addc(&coll, *p);
    }
    sampa_to_biers(b_str(&coll), out);
    if (opt_sampa) {
        const char *a = raw, *e = raw + strlen(raw);
        while (a < e && is_space_c(*a)) a++;
        while (e > a && is_space_c(e[-1])) e--;
        b_adds(out, "   [");
        b_add(out, a, (size_t)(e - a));
        b_addc(out, ']');
    }
    b_free(&coll); b_free(&clean); free(raw); free(text);
}

/* Convert text, keeping each line's own line ending. */
static void convert_text(const char *text, Buf *out) {
    if (!opt_line) { words_mode(text, out); return; }
    size_t n = strlen(text), i = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && text[j] != '\n') j++;
        size_t e = j;
        int cr = e > i && text[e - 1] == '\r';
        if (cr) e--;
        char *ln = xstrndup(text + i, e - i);
        line_mode_one(ln, out);
        free(ln);
        if (cr) b_addc(out, '\r');
        if (j < n) b_addc(out, '\n');
        i = j + 1;
    }
}

/* ======================================================================
 * Dictionary-style entries (spreadsheet cells)
 * ==================================================================== */
typedef struct { char **v; int n, cap; } StrList;
static void sl_add(StrList *l, char *s) {
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 8; l->v = (char **)xrealloc(l->v, sizeof(char *) * l->cap); }
    l->v[l->n++] = s;
}
static void sl_free(StrList *l) { for (int i = 0; i < l->n; i++) free(l->v[i]); free(l->v); l->v = NULL; l->n = l->cap = 0; }

static int is_wordch(uint32_t c) { return is_letter(c) || is_digit_cp(c) || c == '_'; }

/* NBSP and friends count as spaces inside entries */
static char *squash_nbsp(const char *s) {
    Buf b = {0};
    size_t n = strlen(s), i = 0;
    while (i < n) {
        uint32_t cp;
        i += u8_decode(s + i, n - i, &cp);
        if (cp == 0xA0 || cp == 0x202F || cp == 0x2009) cp = ' ';
        u8_put(&b, cp);
    }
    b_str(&b);
    return b.s;
}

/* Split one cell into the forms it lists:
 *   'cûjenè / cûre' -> cûjenè, cûre      '(dis)côpè' -> discôpè
 *   'plope (ou poupli)' -> plope, poupli  'cisète (one -)' -> cisète, one cisète
 *   'sau (fém. : one sau)' -> sau, one sau (fém. etc. dropped)  */
static void split_entry(const char *cell, StrList *forms) {
    char *t0 = normalize(cell), *t1 = squash_nbsp(t0);
    free(t0);
    size_t n = strlen(t1), a = 0;
    while (a < n && is_space_c(t1[a])) a++;
    while (n > a && is_space_c(t1[n - 1])) n--;
    char *text = xstrndup(t1 + a, n - a);
    free(t1);
    n = strlen(text);

    /* optional letters: "(dis)côpè", "b(a)lonci" -> the letters are kept */
    {
        Buf b = {0};
        size_t i = 0;
        while (i < n) {
            if (text[i] == '(') {
                size_t j = i + 1;
                int cnt = 0;
                while (j < n) {
                    uint32_t cp; int l = u8_decode(text + j, n - j, &cp);
                    if (!is_wordch(cp)) break;
                    j += l; cnt++;
                }
                if (cnt > 0 && j < n && text[j] == ')') {
                    uint32_t after = 0, before = 0;
                    int ok = 0;
                    if (j + 1 < n) { u8_decode(text + j + 1, n - j - 1, &after); ok |= is_wordch(after); }
                    if (i > 0) {
                        size_t k = i - 1;
                        while (k > 0 && ((unsigned char)text[k] & 0xC0) == 0x80) k--;
                        u8_decode(text + k, n - k, &before);
                        ok |= is_wordch(before);
                    }
                    if (ok) { b_add(&b, text + i + 1, j - i - 1); i = j + 1; continue; }
                }
            }
            b_addc(&b, text[i++]);
        }
        free(text);
        text = xstrdup(b_str(&b));
        b_free(&b);
        n = strlen(text);
    }

    /* a parenthesis at the very start belongs to the phrase: "(ou) aumâye" */
    int lead = 0;
    if (n > 0 && text[0] == '(') {
        size_t j = 1;
        while (j < n && text[j] != ')') j++;
        if (j < n) {
            size_t k = j + 1;
            while (k < n && is_space_c(text[k])) k++;
            if (k < n) {
                Buf inner = {0}, nt = {0};
                size_t i = 1;
                while (i < j) {                                   /* … and ... become spaces */
                    if (!strncmp(text + i, "\xE2\x80\xA6", 3)) { b_addc(&inner, ' '); i += 3; }
                    else if (!strncmp(text + i, "...", 3) && i + 3 <= j) { b_addc(&inner, ' '); i += 3; }
                    else b_addc(&inner, text[i++]);
                }
                size_t a2 = 0, e2 = inner.n;
                while (a2 < e2 && is_space_c(inner.s[a2])) a2++;
                while (e2 > a2 && is_space_c(inner.s[e2 - 1])) e2--;
                if (e2 > a2) { b_add(&nt, inner.s + a2, e2 - a2); b_addc(&nt, ' '); }
                b_adds(&nt, text + k);
                free(text);
                text = xstrdup(b_str(&nt));
                b_free(&nt); b_free(&inner);
                n = strlen(text);
                lead = 1;
            }
        }
    }

    /* split at / , = ; ( ) "(ou " and (unless led by a parenthesis) " ou " */
    StrList parts = {0};
    size_t start = 0, i = 0;
    while (i <= n) {
        size_t seplen = 0;
        if (i < n) {
            char c = text[i];
            if (c == '/' || c == ',' || c == '=' || c == ';' || c == ')') seplen = 1;
            else if (c == '(') {
                size_t j = i + 1;
                while (j < n && is_space_c(text[j])) j++;
                if (j + 1 < n && text[j] == 'o' && text[j + 1] == 'u' && j + 2 < n && is_space_c(text[j + 2])) {
                    j += 2;
                    while (j < n && is_space_c(text[j])) j++;
                    seplen = j - i;
                } else seplen = 1;
            } else if (!lead && is_space_c(c) && i > 0 && !is_space_c(text[i - 1])) {
                size_t j = i;
                while (j < n && is_space_c(text[j])) j++;
                if (j + 1 < n && text[j] == 'o' && text[j + 1] == 'u' && j + 2 < n && is_space_c(text[j + 2])) {
                    size_t k = j + 2;
                    while (k < n && is_space_c(text[k])) k++;
                    if (k < n) seplen = k - i;
                }
            }
        }
        if (i == n) { sl_add(&parts, xstrndup(text + start, n - start)); break; }
        if (seplen) { sl_add(&parts, xstrndup(text + start, i - start)); i += seplen; start = i; }
        else i++;
    }

    char *head = xstrdup("");
    for (int pi = 0; pi < parts.n; pi++) {
        const char *p = parts.v[pi];
        size_t pn = strlen(p), k = 0;
        Buf joined = {0};
        int first = 1, firsttok_done = 0;
        (void)firsttok_done;
        while (k < pn) {
            while (k < pn && is_space_c(p[k])) k++;
            if (k >= pn) break;
            size_t e = k;
            while (e < pn && !is_space_c(p[e])) e++;
            size_t tl = e - k;
            const char *tok = p + k;
            int skip = 0;
            if ((tl == 1 && tok[0] == ':') || (tl == 3 && !strncmp(tok, "...", 3)) ||
                (tl == 3 && !strncmp(tok, "\xE2\x80\xA6", 3)) == 1) skip = (tl == 1 || tl == 3);
            if (tl == 3 && !strncmp(tok, "...", 3)) skip = 1;
            if (!skip) {                       /* notes such as  fém.  masc.:  fem: */
                size_t q = 0, letters = 0;
                while (q < tl) {
                    uint32_t cp; int l = u8_decode(tok + q, tl - q, &cp);
                    if (!is_letter(cp)) break;
                    q += l; letters++;
                }
                if (letters > 0) {
                    size_t rest = tl - q;
                    if ((rest == 1 && (tok[q] == '.' || tok[q] == ':')) ||
                        (rest == 2 && tok[q] == '.' && tok[q + 1] == ':')) skip = 1;
                }
            }
            if (!skip) {
                if (!first) b_addc(&joined, ' ');
                first = 0;
                if (tl == 1 && tok[0] == '-') b_adds(&joined, head);       /* (one -) = one + head word */
                else b_add(&joined, tok, tl);
            }
            k = e;
        }
        size_t a3 = 0, e3 = joined.n;
        const char *js = b_str(&joined);
        while (a3 < e3 && strchr(" :.-", js[a3])) a3++;
        while (e3 > a3 && strchr(" :.-", js[e3 - 1])) e3--;
        if (e3 > a3) {
            char *form = xstrndup(js + a3, e3 - a3);
            sl_add(forms, form);
            if (!head[0]) {
                size_t h = 0;
                while (form[h] && !is_space_c(form[h])) h++;
                free(head);
                head = xstrndup(form, h);
            }
        }
        b_free(&joined);
    }
    free(head);
    sl_free(&parts);
    free(text);
}

static int starts_with_vowel_cp(const char *s) {
    uint32_t cp;
    u8_decode(s, strlen(s), &cp);
    if (cp < 128) return cp && strchr("aeiouy", (int)cp) != NULL;
    switch (cp) {
    case 0xE0: case 0xE2: case 0xE4: case 0xE5: case 0xE8: case 0xE9: case 0xEA: case 0xEB:
    case 0xEE: case 0xEF: case 0xF4: case 0xF6: case 0xFB: case 0xFC: return 1;
    }
    return 0;
}

/* X-SAMPA for a cell; the forms are separated by two spaces, hyphens kept. */
static char *entry_sampa(const char *cell) {
    StrList forms = {0};
    split_entry(cell, &forms);
    Buf all = {0};
    int nalt = 0;
    for (int f = 0; f < forms.n; f++) {
        const char *form = forms.v[f];
        size_t n = strlen(form), pos = 0, ws, we;
        StrList lw = {0};
        size_t *st = NULL, *en = NULL;
        int nw = 0;
        while (find_word(form, n, pos, &ws, &we)) {
            st = (size_t *)xrealloc(st, sizeof(size_t) * (nw + 1));
            en = (size_t *)xrealloc(en, sizeof(size_t) * (nw + 1));
            st[nw] = ws; en[nw] = we; nw++;
            sl_add(&lw, lower_utf8(form + ws, we - ws));
            pos = we;
        }
        if (nw == 0) { sl_free(&lw); free(st); free(en); continue; }
        if (nalt++) b_adds(&all, "  ");
        size_t prev_end = 0;
        for (int k = 0; k < nw; k++) {
            const Ent *e = lookup_word(lw.v[k]);
            if (k > 0) {
                int hyph = 0;
                for (size_t q = prev_end; q < st[k]; q++) if (form[q] == '-') hyph = 1;
                b_addc(&all, hyph ? '-' : ' ');
            }
            b_adds(&all, e->nospace);
            size_t ll = strlen(lw.v[k]), sl = strlen(e->nospace);
            if (ll > 0 && lw.v[k][ll - 1] == 't' && !(sl > 0 && e->nospace[sl - 1] == 't') && k + 1 < nw) {
                /* a final t before a hyphen and a vowel is said (tot-à-l'eûre) */
                size_t a = en[k], b = st[k + 1];
                while (a < b && is_space_c(form[a])) a++;
                while (b > a && is_space_c(form[b - 1])) b--;
                if (b - a == 1 && form[a] == '-' && starts_with_vowel_cp(lw.v[k + 1])) b_addc(&all, 't');
            }
            prev_end = en[k];
        }
        sl_free(&lw); free(st); free(en);
    }
    sl_free(&forms);
    b_str(&all);
    return all.s;
}

/* ======================================================================
 * Table output (default for words given on the command line)
 * ==================================================================== */
static const char *HEADERS[3] = {"Feller Word", "X-SAMPA", "Kelly Biers Spelling"};
static const size_t WIDTHS[3] = {20, 20, 24};

typedef struct { char *c[3]; } TRow;

static TRow table_row(const char *entry) {
    TRow r;
    char *norm = normalize(entry);
    size_t n = strlen(norm), pos = 0, ws, we;
    Buf sp = {0}, bi = {0};
    int first = 1;
    while (find_word(norm, n, pos, &ws, &we)) {
        char *lw = lower_utf8(norm + ws, we - ws);
        if (!first) b_addc(&sp, ' ');
        first = 0;
        b_adds(&sp, lookup_word(lw)->nospace);
        free(lw);
        pos = we;
    }
    free(norm);
    words_mode(entry, &bi);
    r.c[0] = xstrdup(entry);
    r.c[1] = xstrdup(b_str(&sp));
    r.c[2] = xstrdup(b_str(&bi));
    b_free(&sp); b_free(&bi);
    return r;
}
static void pad_to(Buf *b, const char *s, size_t w) {
    b_adds(b, s);
    for (size_t k = u8_count(s); k < w; k++) b_addc(b, ' ');
}
static void print_table(TRow *rows, int nr, int header, int header_only) {
    size_t w[3];
    for (int i = 0; i < 3; i++) {
        w[i] = WIDTHS[i];
        if (u8_count(HEADERS[i]) > w[i]) w[i] = u8_count(HEADERS[i]);
        for (int r = 0; r < nr; r++) if (u8_count(rows[r].c[i]) > w[i]) w[i] = u8_count(rows[r].c[i]);
    }
    Buf o = {0};
    if (header || header_only) {
        Buf line = {0};
        for (int i = 0; i < 3; i++) { if (i) b_adds(&line, " | "); pad_to(&line, HEADERS[i], w[i]); }
        while (line.n && line.s[line.n - 1] == ' ') line.n--;
        b_add(&o, line.s, line.n); b_addc(&o, '\n');
        for (size_t k = 0; k < w[0] + w[1] + w[2] + 6; k++) b_addc(&o, '-');
        b_addc(&o, '\n');
        b_free(&line);
    }
    for (int r = 0; r < nr; r++) {
        Buf line = {0};
        for (int i = 0; i < 3; i++) { if (i) b_adds(&line, " | "); pad_to(&line, rows[r].c[i], w[i]); }
        while (line.n && line.s[line.n - 1] == ' ') line.n--;
        b_add(&o, line.s, line.n); b_addc(&o, '\n');
        b_free(&line);
    }
    emit(1, b_str(&o), o.n);
    b_free(&o);
}

/* ======================================================================
 * Subtitle files (.srt / .vtt): only the text lines are converted
 * ==================================================================== */
static int is_timing_line(const char *s, size_t n) {
    size_t i = 0;
    while (i < n && is_space_c(s[i])) i++;
    int d = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') { i++; d++; }
    if (d < 1 || d > 2 || i >= n || s[i] != ':') return 0;
    i++;
    d = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') { i++; d++; }
    if (d != 2) return 0;
    if (i < n && s[i] == ':') {
        i++; d = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') { i++; d++; }
        if (d != 2) return 0;
    }
    if (i >= n || (s[i] != ',' && s[i] != '.')) return 0;
    i++; d = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') { i++; d++; }
    if (d != 3) return 0;
    while (i < n && is_space_c(s[i])) i++;
    return i + 2 < n + 0 && !strncmp(s + i, "-->", 3);
}
static int convert_subtitles(const char *src, const char *dst) {
    size_t n;
    char *raw = read_file(src, &n);
    size_t un;
    char *data = to_utf8(raw, n, &un);
    free(raw);
    size_t i = 0;
    if (un >= 3 && !strncmp(data, "\xEF\xBB\xBF", 3)) i = 3;
    Buf out = {0};
    int count = 0;
    while (i < un) {
        size_t j = i;
        while (j < un && data[j] != '\n') j++;
        size_t e = j;
        int cr = e > i && data[e - 1] == '\r';
        if (cr) e--;
        const char *body = data + i;
        size_t bl = e - i;
        size_t a = 0, z = bl;
        while (a < z && is_space_c(body[a])) a++;
        while (z > a && is_space_c(body[z - 1])) z--;
        int digits = z > a;
        for (size_t k = a; k < z; k++) if (body[k] < '0' || body[k] > '9') digits = 0;
        int keep = (z == a) || digits || is_timing_line(body, bl) || !strncmp(body, "WEBVTT", bl < 6 ? bl : 6) ||
                   (bl >= 4 && !strncmp(body, "NOTE", 4)) || (bl >= 5 && !strncmp(body, "STYLE", 5));
        if (bl >= 6 && !strncmp(body, "WEBVTT", 6)) keep = 1;
        else if (bl < 6 && bl > 0 && !strncmp(body, "WEBVTT", bl) && !(z == a)) keep = 0;
        if (keep) b_add(&out, body, bl);
        else {
            char *ln = xstrndup(body, bl);
            if (opt_line) line_mode_one(ln, &out); else words_mode(ln, &out);
            free(ln);
            count++;
        }
        if (cr) b_addc(&out, '\r');
        if (j < un) b_addc(&out, '\n');
        i = j + 1;
    }
    write_file(dst, b_str(&out), out.n);
    b_free(&out);
    free(data);
    return count;
}

/* ======================================================================
 * CSV files: add X_SAMPA and Kelly Biers columns
 * ==================================================================== */
typedef struct { char **c; int n, cap; } CRow;
typedef struct { CRow *r; int n, cap; } Csv;

static void crow_add(CRow *r, char *s) {
    if (r->n == r->cap) { r->cap = r->cap ? r->cap * 2 : 8; r->c = (char **)xrealloc(r->c, sizeof(char *) * r->cap); }
    r->c[r->n++] = s;
}
static void crow_set(CRow *r, int col, const char *val) {
    while (r->n <= col) crow_add(r, xstrdup(""));
    free(r->c[col]);
    r->c[col] = xstrdup(val);
}
static char *trim_dup(const char *s) {
    size_t a = 0, n = strlen(s);
    while (a < n && is_space_c(s[a])) a++;
    while (n > a && is_space_c(s[n - 1])) n--;
    return xstrndup(s + a, n - a);
}
static int icontains(const char *hay, const char *needle) {
    char *h = lower_utf8(hay, strlen(hay)), *nd = lower_utf8(needle, strlen(needle));
    int r = strstr(h, nd) != NULL;
    free(h); free(nd);
    return r;
}
static void csv_parse(const char *s, size_t n, char delim, Csv *csv) {
    CRow row = {0};
    Buf f = {0};
    int inq = 0, any = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (inq) {
            if (c == '"') { if (i + 1 < n && s[i + 1] == '"') { b_addc(&f, '"'); i++; } else inq = 0; }
            else b_addc(&f, c);
            continue;
        }
        if (c == '"' && f.n == 0) { inq = 1; any = 1; }
        else if (c == delim) { crow_add(&row, xstrdup(b_str(&f))); b_clear(&f); any = 1; }
        else if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < n && s[i + 1] == '\n') i++;
            crow_add(&row, xstrdup(b_str(&f)));
            b_clear(&f);
            if (csv->n == csv->cap) { csv->cap = csv->cap ? csv->cap * 2 : 64; csv->r = (CRow *)xrealloc(csv->r, sizeof(CRow) * csv->cap); }
            csv->r[csv->n++] = row;
            memset(&row, 0, sizeof row);
            any = 0;
        } else { b_addc(&f, c); any = 1; }
    }
    if (any || f.n || row.n) {
        crow_add(&row, xstrdup(b_str(&f)));
        if (csv->n == csv->cap) { csv->cap = csv->cap ? csv->cap * 2 : 64; csv->r = (CRow *)xrealloc(csv->r, sizeof(CRow) * csv->cap); }
        csv->r[csv->n++] = row;
    }
    b_free(&f);
}
static void csv_cell_out(Buf *o, const char *s, char delim) {
    int q = 0;
    for (const char *p = s; *p; p++) if (*p == delim || *p == '"' || *p == '\r' || *p == '\n') q = 1;
    if (!q) { b_adds(o, s); return; }
    b_addc(o, '"');
    for (const char *p = s; *p; p++) { if (*p == '"') b_addc(o, '"'); b_addc(o, *p); }
    b_addc(o, '"');
}
static int is_abbrev(const char *s) {            /* DVD, TV, SMS: nothing to convert */
    size_t n = strlen(s);
    if (n < 2 || n > 6) return 0;
    for (size_t i = 0; i < n; i++) if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9'))) return 0;
    return 1;
}

static void csv_process(const char *src, const char *dst, const char *colspec, int keep_existing) {
    size_t n0, n;
    char *raw = read_file(src, &n0);
    char *data = to_utf8(raw, n0, &n);
    free(raw);
    int bom = n >= 3 && !strncmp(data, "\xEF\xBB\xBF", 3);
    const char *body = data + (bom ? 3 : 0);
    size_t bn = n - (bom ? 3 : 0);
    int crlf = 0;
    for (size_t i = 0; i + 1 < bn; i++) if (body[i] == '\r' && body[i + 1] == '\n') { crlf = 1; break; }
    /* delimiter: the commonest of , ; tab on the first line (outside quotes) */
    int cnt[3] = {0, 0, 0}, inq = 0;
    for (size_t i = 0; i < bn && !(body[i] == '\n' && !inq); i++) {
        if (body[i] == '"') inq = !inq;
        else if (!inq) { if (body[i] == ',') cnt[0]++; else if (body[i] == ';') cnt[1]++; else if (body[i] == '\t') cnt[2]++; }
    }
    char delim = ',';
    if (cnt[1] > cnt[0] && cnt[1] >= cnt[2]) delim = ';';
    else if (cnt[2] > cnt[0] && cnt[2] > cnt[1]) delim = '\t';

    Csv csv = {0};
    csv_parse(body, bn, delim, &csv);

    if (!colspec) colspec = "feller";
    int letter = strlen(colspec) >= 1 && strlen(colspec) <= 3;
    for (const char *p = colspec; *p && letter; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) letter = 0;
    int lcol = -1;
    if (letter) { lcol = 0; for (const char *p = colspec; *p; p++) lcol = lcol * 26 + ((*p | 32) - 'a' + 1); lcol--; }

    int hrow = -1, fcol = -1;
    for (int r = 0; r < csv.n && r < 20 && hrow < 0; r++) {
        if (letter) {
            if (lcol < csv.r[r].n) { char *t = trim_dup(csv.r[r].c[lcol]); if (t[0]) { hrow = r; fcol = lcol; } free(t); }
        } else {
            for (int c = 0; c < csv.r[r].n; c++) if (icontains(csv.r[r].c[c], colspec)) { hrow = r; fcol = c; break; }
        }
    }
    if (hrow < 0) die("%s: no column '%s' found in the first 20 rows (use --column NAME or a letter such as C)", src, colspec);

    CRow *h = &csv.r[hrow];
    int scol = -1, bcol = -1, last = h->n;
    while (last > 0) { char *t = trim_dup(h->c[last - 1]); int e = t[0] == 0; free(t); if (!e) break; last--; }
    for (int c = 0; c < h->n; c++) {
        if (c == fcol) continue;
        if (scol < 0 && icontains(h->c[c], "sampa")) scol = c;
        if (bcol < 0 && icontains(h->c[c], "biers")) bcol = c;
    }
    if (scol < 0) { scol = last++; crow_set(h, scol, "X_SAMPA"); }
    if (bcol < 0) { bcol = last++; crow_set(h, bcol, "Kelly Biers"); }

    int words = 0, filled = 0;
    char skipped[256] = "";
    for (int r = hrow + 1; r < csv.n; r++) {
        CRow *row = &csv.r[r];
        if (fcol >= row->n) continue;
        char *cell = trim_dup(row->c[fcol]);
        if (!cell[0]) { free(cell); continue; }
        words++;
        if (is_abbrev(cell)) {
            if (strlen(skipped) + strlen(cell) + 3 < sizeof skipped) { if (skipped[0]) strcat(skipped, ", "); strcat(skipped, cell); }
            if (!keep_existing) { crow_set(row, scol, ""); crow_set(row, bcol, ""); }
            free(cell);
            continue;
        }
        int have_s = scol < row->n && row->c[scol][0], have_b = bcol < row->n && row->c[bcol][0];
        if (keep_existing && have_s && have_b) { free(cell); continue; }
        char *sp = entry_sampa(cell), *bi = biers_of(sp);
        if (!(keep_existing && have_s)) crow_set(row, scol, sp);
        if (!(keep_existing && have_b)) crow_set(row, bcol, bi);
        filled++;
        free(sp); free(bi); free(cell);
    }

    Buf o = {0};
    if (bom) b_adds(&o, "\xEF\xBB\xBF");
    for (int r = 0; r < csv.n; r++) {
        for (int c = 0; c < csv.r[r].n; c++) { if (c) b_addc(&o, delim); csv_cell_out(&o, csv.r[r].c[c], delim); }
        if (crlf) b_addc(&o, '\r');
        b_addc(&o, '\n');
    }
    write_file(dst, b_str(&o), o.n);
    char msg[512];
    snprintf(msg, sizeof msg, "%s: %d words from column %d, %d rows filled%s%s; saved %s\n", src, words, fcol + 1, filled,
             skipped[0] ? "; left blank (abbreviations): " : "", skipped, dst);
    emit(1, msg, strlen(msg));
    b_free(&o);
    free(data);
}

/* ======================================================================
 * Command line
 * ==================================================================== */
static void usage(void) {
    out_s(
        "biers " VERSION " - Walloon (Feller / Namur spelling) to Wisconsin Walloon in Kelly Biers' spelling\n"
        "\n"
        "Usage:\n"
        "  biers WORD...              table of Feller | X-SAMPA | Biers, one row per argument\n"
        "  biers --plain TEXT         just the converted text\n"
        "  biers -f in.txt [-o out.txt]    convert a text file (line endings kept)\n"
        "  biers --srt a.srt [b.srt...]    subtitles: numbers and timestamps kept, saved as NAME_biers.srt\n"
        "  biers --csv words.csv [--column C|Feller] [-o out.csv]\n"
        "                             add X_SAMPA and Kelly Biers columns (UTF-8 CSV from Excel/Sheets)\n"
        "  biers -i                   interactive: type words, get rows\n"
        "  type file.txt | biers      convert text from standard input\n"
        "\n"
        "Options:\n"
        "  --sampa          also show the X-SAMPA phonemes in brackets\n"
        "  --mode line      send whole lines through the rules (liaison across words);\n"
        "                   punctuation and capitals are dropped\n"
        "  --keep-existing  CSV: leave cells that already hold a value\n"
        "  -h, --help       this help        --version\n"
        "\n"
        "Text is read and written as UTF-8 (files that are not valid UTF-8 are read as Windows-1252).\n"
        "Words like in.ne / on.m keep their dot; a trailing ' marks an elision (l', dj').\n"
        "\n"
        "Credits: grapheme-to-phoneme rules gp-wa by Philippe Boula de Mareuil;\n"
        "spelling: Kelly Biers and Ellen Osterhaus, Wisconsin Walloon (2021).\n");
}

static char *default_out(const char *in, const char *suffix_ext_default) {
    size_t n = strlen(in), dot = n;
    for (size_t i = n; i > 0; i--) { if (in[i - 1] == '.') { dot = i - 1; break; } if (in[i - 1] == '/' || in[i - 1] == '\\') break; }
    Buf b = {0};
    b_add(&b, in, dot);
    b_adds(&b, "_biers");
    if (dot < n) b_adds(&b, in + dot); else b_adds(&b, suffix_ext_default);
    b_str(&b);
    return b.s;
}

static int run(int argc, char **argv) {
    const char *file = NULL, *outpath = NULL, *csvpath = NULL, *colspec = NULL;
    char **texts = (char **)xmalloc(sizeof(char *) * (argc + 1));
    char **srts = (char **)xmalloc(sizeof(char *) * (argc + 1));
    int nt = 0, ns = 0, interactive = 0, keep_existing = 0, help = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-h") || !strcmp(a, "--help") || !strcmp(a, "/?")) help = 1;
        else if (!strcmp(a, "--version")) { out_s("biers " VERSION "\n"); return 0; }
        else if (!strcmp(a, "--sampa")) opt_sampa = 1;
        else if (!strcmp(a, "--plain")) opt_plain = 1;
        else if (!strcmp(a, "--keep-existing")) keep_existing = 1;
        else if (!strcmp(a, "-i") || !strcmp(a, "--interactive")) interactive = 1;
        else if (!strcmp(a, "--mode")) {
            if (++i >= argc) die("--mode needs words or line");
            if (!strcmp(argv[i], "line")) opt_line = 1;
            else if (!strcmp(argv[i], "words")) opt_line = 0;
            else die("--mode must be words or line");
        }
        else if (!strcmp(a, "-f") || !strcmp(a, "--file")) { if (++i >= argc) die("%s needs a file name", a); file = argv[i]; }
        else if (!strcmp(a, "-o") || !strcmp(a, "--output")) { if (++i >= argc) die("%s needs a file name", a); outpath = argv[i]; }
        else if (!strcmp(a, "--csv")) { if (++i >= argc) die("--csv needs a file name"); csvpath = argv[i]; }
        else if (!strcmp(a, "--column")) { if (++i >= argc) die("--column needs a name or letter"); colspec = argv[i]; }
        else if (!strcmp(a, "--srt")) {
            if (i + 1 >= argc || argv[i + 1][0] == '-') die("--srt needs at least one file");
            while (i + 1 < argc && argv[i + 1][0] != '-') srts[ns++] = argv[++i];
        }
        else if (a[0] == '-' && a[1] == '-' && a[2]) die("unknown option %s (try --help)", a);
        else texts[nt++] = argv[i];
    }
    if (help) { usage(); return 0; }

    if (ns) {
        if (outpath && ns > 1) die("-o can only be used with one subtitle file");
        for (int i = 0; i < ns; i++) {
            char *dst = outpath ? xstrdup(outpath) : default_out(srts[i], ".srt");
            int c = convert_subtitles(srts[i], dst);
            char msg[1024];
            snprintf(msg, sizeof msg, "%s: %d text lines converted, timing kept; saved %s\n", srts[i], c, dst);
            emit(1, msg, strlen(msg));
            free(dst);
        }
        return 0;
    }
    if (csvpath) {
        char *dst = outpath ? xstrdup(outpath) : default_out(csvpath, ".csv");
        csv_process(csvpath, dst, colspec, keep_existing);
        free(dst);
        return 0;
    }
    if (interactive) {
        out_s("Type Walloon words; press Ctrl-Z then Enter (Ctrl-D on Linux) to quit.\n");
        Buf line = {0};
        if (opt_plain) {
            while (read_line(&line)) {
                size_t n = line.n;
                while (n && (line.s[n - 1] == '\n' || line.s[n - 1] == '\r')) n--;
                char *ln = xstrndup(line.s, n);
                Buf o = {0};
                b_adds(&o, "  ");
                convert_text(ln, &o);
                b_addc(&o, '\n');
                emit(1, b_str(&o), o.n);
                b_free(&o); free(ln);
            }
        } else {
            print_table(NULL, 0, 0, 1);
            while (read_line(&line)) {
                char *ln = trim_dup(b_str(&line));
                if (ln[0]) { TRow r = table_row(ln); print_table(&r, 1, 0, 0); }
                free(ln);
            }
        }
        return 0;
    }
    if (nt && !opt_plain && !file) {
        TRow *rows = (TRow *)xmalloc(sizeof(TRow) * nt);
        int nr = 0;
        for (int i = 0; i < nt; i++) { char *t = trim_dup(texts[i]); if (t[0]) rows[nr++] = table_row(texts[i]); free(t); }
        print_table(rows, nr, 1, 0);
        return 0;
    }

    char *src;
    size_t sn;
    int from_file = 0;
    if (file) { size_t rn; char *raw = read_file(file, &rn); src = to_utf8(raw, rn, &sn); free(raw); from_file = 1; }
    else if (nt) {
        Buf j = {0};
        for (int i = 0; i < nt; i++) { if (i) b_addc(&j, ' '); b_adds(&j, texts[i]); }
        src = xstrdup(b_str(&j)); b_free(&j);
    } else {
        if (stdin_is_tty()) { usage(); return 0; }
        size_t rn; char *raw = read_all_stdin(&rn); src = to_utf8(raw, rn, &sn); free(raw);
    }
    Buf o = {0};
    convert_text(src, &o);
    if (!from_file && (o.n == 0 || o.s[o.n - 1] != '\n')) b_addc(&o, '\n');
    if (outpath) write_file(outpath, b_str(&o), o.n);
    else emit(1, b_str(&o), o.n);
    return 0;
}

#ifdef _WIN32
int main(void) {
    int argc = 0;
    wchar_t **wa = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = (char **)xmalloc(sizeof(char *) * (argc + 1));
    io_init();
    for (int i = 0; i < argc; i++) argv[i] = from_wide(wa[i], -1, NULL);
    argv[argc] = NULL;
    return run(argc, argv);
}
#else
int main(int argc, char **argv) {
    io_init();
    int r = run(argc, argv);
    fflush(stdout);
    return r;
}
#endif
