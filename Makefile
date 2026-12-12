# make          -> build/biers (Linux, needs flex + cc)
# make windows  -> build/biers-x64.exe, build/biers-x86.exe (needs: pip install ziglang)
all:
	python3 build.py
windows:
	python3 build.py --windows
install: all
	install -m 755 build/biers /usr/local/bin/biers
