#!/usr/bin/env python3
"""Checks the on-device LXR importer (src/deluge/dsp/elixir/lxr_kit_import.cpp) against convert.py:
every kit convert.py wrote must come out of the C++ importer byte for byte (line endings aside).

    python3 convert.py --lxr LXR --out OUT "Pack=path" ...
    g++ -O1 -std=gnu++20 -I../../../src/deluge import_cli.cpp ../../../src/deluge/dsp/elixir/lxr_kit_import.cpp -o import_cli
    python3 check_import.py OUT ./import_cli "Pack=path" ...
"""
import os, re, subprocess, sys, tempfile

out, cli = sys.argv[1], sys.argv[2]
packs = dict(p.split("=", 1) for p in sys.argv[3:])
pairs = []
for line in open(f"{out}/conversion-report.txt"):
    m = re.match(r"(\S.*?)\.XML  <- (.*)$", line.rstrip("\r\n"))
    if m:
        rel, src = m.groups()
        pairs.append((rel, os.path.join(packs[rel.split("/")[0]], src)))
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run([cli, tmp] + [p[1] for p in pairs], check=True, capture_output=True)
    bad = 0
    for i, (rel, _) in enumerate(pairs):
        py = open(f"{out}/KITS/Elixir Drums/{rel}.XML", newline="").read().replace("\r\n", "\n")
        cc = open(f"{tmp}/{i}.XML").read()
        if py != cc:
            bad += 1
            print("differs:", rel)
print(f"{len(pairs)} kits compared, {bad} different")
sys.exit(1 if bad else 0)
