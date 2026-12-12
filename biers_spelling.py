"""
biers_spelling.py - write SAMPA phonemes (as produced by Philippe Boula de
Mareuil's gp-wa.l rules, and as in the X_Sampa column of
Walloon_Verbs_Transcription_Master) in Kelly Biers' English-based Wisconsin
Walloon spelling.

The spelling choices follow the Feller/Biers verb list:

  a, a:   -> ah      (ahbaht)          E, E:  -> eh     (behrauleh, brehr)
  e, e:   -> ey                        i, i:  -> ee     (abiyi -> ahbeeyee)
  O, O:   -> oh      (bwohr)           o, o:  -> au     (kauseh, aur)
  u, u:   -> oo                        2, 9   -> euh
  y, y:   -> i       (abumè -> ahbimeh, valu -> vahli)
          but y + one consonant at the end of a word -> u C e
                     (lûre -> lure, keûse -> kusse)
  a~ -> aunh   E~ -> anh   e~ -> eynh   o~ -> onh   9~ -> unh
          (the h is kept before n/m + vowel: jin.nè -> jhanhneh, but a
           word-final nasal + n drops it: samwin.ne -> samwan)
  tS -> ch, but tch at the end of a word (rautch)
  e + y glide -> ey (chicoréye -> sheekohrey)
  doubled consonants are written once, except nn (ènn'alè -> ehnnahleh)
  S -> sh   Z -> jh   tS -> ch   dZ -> j   J -> ny   j -> y   R -> r
  C, x (Liège xh/jh sounds) -> sh, as in Namur (ricnoxhe -> reeknohsh)

Everything is per sound; spacing between words is kept as it is.
"""

import re

SAMPA = {
    "a~": "aunh", "E~": "anh", "e~": "eynh", "o~": "onh", "9~": "unh",
    "a:": "ah", "a": "ah",
    "E:": "eh", "E": "eh",
    "e:": "ey", "e": "ey",
    "i:": "ee", "i": "ee",
    "y:": "Y", "y": "Y",          # resolved in spell_word()
    "O:": "oh", "O": "oh",
    "o:": "au", "o": "au",
    "u:": "oo", "u": "oo",
    "2:": "euh", "2": "euh", "9:": "euh", "9": "euh", "@": "eh",
    "tS": "ch", "dZ": "j", "S": "sh", "Z": "jh", "J": "ny", "N": "ng",
    "C": "sh", "x": "sh", "R": "r", "r": "r", "j": "y", "w": "w", "H": "w",
}
for _c in "bdfghklmnpstvz":
    SAMPA[_c] = _c
KEYS = sorted(SAMPA, key=len, reverse=True)
VOWEL_SYMBOLS = {k for k in SAMPA if k[0] in "aEeiyOou29@"}


def tokenize(word):
    """Split one SAMPA word into symbols; unknown characters are skipped."""
    out, i = [], 0
    while i < len(word):
        for k in KEYS:
            if word.startswith(k, i):
                out.append(k)
                i += len(k)
                break
        else:
            i += 1
    return out


def spell_word(word):
    ph = tokenize(word)
    out = []
    i = 0
    while i < len(ph):
        p = ph[i]
        g = SAMPA[p]
        last = i == len(ph) - 1
        if g == "Y":
            # y + exactly one final consonant -> u C e (lure, kusse)
            if i == len(ph) - 2 and ph[-1] not in VOWEL_SYMBOLS:
                c = SAMPA[ph[-1]]
                out.append("u" + ("ss" if c == "s" else c) + "e")
                break
            g = "i"
        elif p.endswith("~") and i == len(ph) - 2 and ph[-1] == "n":
            # nasal vowel + final n is written without the h (samwin.ne -> samwan)
            out.append(g[:-1])
            break
        elif p == "j" and out and out[-1].endswith("y"):
            g = ""                      # éye: ey + y glide -> ey, not eyy
        elif i > 0 and p == ph[i - 1] and p not in VOWEL_SYMBOLS and p != "n":
            g = ""                      # doubled consonant -> one (èlle -> ehl); nn is kept
        elif p == "tS" and last:
            g = "tch"                   # final ch is written tch (rautch)
        out.append(g)
        i += 1
    return "".join(out)


def sampa_to_biers(sampa):
    """Convert a SAMPA string (one or more words) to Biers spelling.
    Spaces and hyphens between words are kept."""
    return re.sub(r"[^\s-]+", lambda m: spell_word(m.group(0)), sampa)
