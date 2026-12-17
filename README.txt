biers - Walloon (Feller) -> Kelly Biers spelling, one C program for Linux and Windows
=====================================================================================
Contents
  biers.c          the program (same source for both platforms)
  gp-wa.l          Philippe Boula de Mareuil's flex IPA rules (compiled into the program)
  biers_spelling.py + flexwa2biers.py  supply the Wisconsin rule patch to build.py (also the Python tool)
  build.py, Makefile
  prebuilt/        biers (Linux x86-64), biers-x64.exe, biers-x86.exe (static, no install needed)

Build on Linux:     sudo apt install flex gcc ; make   (not "make biers"; that bypasses the rules)
                    then run:  ./build/biers abatu
Build Windows exes: pip install ziglang ; make windows      (works from Linux)

Use (same on both):
  biers abatu cûjenè              table: Feller | X-SAMPA | Kelly Biers
  biers --plain "Dji sos ben binâ !"
  biers -f prayer.txt -o out.txt  (line endings kept)
  biers --srt movie.srt           -> movie_biers.srt, timestamps kept
  biers --csv words.csv --column C   adds X_SAMPA and Kelly Biers columns
  biers -i                        interactive;  type file.txt | biers  also works
  options: --sampa, --mode line, --keep-existing, --help
.xlsx is not read directly: export to CSV (UTF-8) first.
Windows exes use the Universal CRT (built into Windows 10/11).
