#!/usr/bin/env python3
"""Build biers (Linux / Windows) from biers.c + gp-wa.l (+ Wisconsin patch).

  python3 build.py            -> build/biers            (native, gcc/cc)
  python3 build.py --windows  -> build/biers-x64.exe and build/biers-x86.exe
                                 (static, cross-compiled with Zig: pip install ziglang)
Needs flex.  gp-wa.l must sit next to this script (or use --rules).
"""
import argparse, os, shutil, subprocess, sys, tempfile
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from flexwa2biers import read_rules, insert_rules, WISCONSIN_PATCH  # needs biers_spelling.py beside it

GLUE = r'''
#include <stdio.h>
#include <string.h>
int wa_printf(const char *fmt, ...);
void wa_write(const char *s, int n);
#define printf wa_printf
#define ECHO wa_write(yytext, (int)yyleng)
#define main gp_wa_unused_main
#include "lex.yy.c"
#undef main
#undef printf
#ifndef yywrap
int yywrap(void) { return 1; }
#endif
int wa_scan(const char *in, int len) {
    YY_BUFFER_STATE b = yy_scan_bytes(in, len);
    while (yylex()) ;
    yy_delete_buffer(b);
    return 0;
}
'''

def run(cmd, cwd):
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if r.returncode:
        sys.exit("failed: %s\n%s%s" % (" ".join(map(str, cmd)), r.stdout, r.stderr))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rules", default=str(HERE / "gp-wa.l"))
    ap.add_argument("--windows", action="store_true")
    ap.add_argument("--no-patch", action="store_true")
    ap.add_argument("--flex", default=shutil.which("flex"))
    ap.add_argument("--cc", default=shutil.which("cc") or shutil.which("gcc"))
    ap.add_argument("--out", default=str(HERE / "build"))
    a = ap.parse_args()
    if not a.flex: sys.exit("flex not found (apt install flex)")
    src = read_rules(a.rules)
    if not a.no_patch:
        src = insert_rules(src, WISCONSIN_PATCH.encode("latin-1"))
    out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        (td / "gp-wa.l").write_bytes(src)
        (td / "glue.c").write_text(GLUE)
        shutil.copy(HERE / "biers.c", td / "biers.c")
        run([a.flex, "-8", "-o", "lex.yy.c", "gp-wa.l"], td)
        flags = ["-O2", "-w"]
        if a.windows:
            for tgt, name in (("x86_64-windows-gnu", "biers-x64.exe"), ("x86-windows-gnu", "biers-x86.exe")):
                run([sys.executable, "-m", "ziglang", "cc", "-target", tgt, "-O2", "-s", "-w",
                     "-o", str(out / name), "biers.c", "glue.c"], td)
                print("built", out / name)
        else:
            if not a.cc: sys.exit("no C compiler")
            run([a.cc] + flags + ["-o", str(out / "biers"), "biers.c", "glue.c"], td)
            print("built", out / "biers")
main()
