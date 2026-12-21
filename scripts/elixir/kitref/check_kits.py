#!/usr/bin/env python3
"""Kit-level check: every converted kit row against the same LXR kit loaded into Erica's original
voice code through its own MIDI parser. Usage:
    check_kits.py <converter out dir> <pack root>... (as given to convert.py, "Name=path")
needs the kitref and port_kit binaries in $BIN (build.sh, and port_kit.cpp built like run.sh's port)."""
import os, re, subprocess, sys, glob
import numpy as np
out, packs = sys.argv[1], dict(p.split("=", 1) for p in sys.argv[2:])
BIN = os.environ.get("BIN", ".")
BLOCKS = int(os.environ.get("BLOCKS", "700"))
work = os.environ.get("WORK", "/tmp/kitref-work")
os.makedirs(f"{work}/out", exist_ok=True)
for f in glob.glob(f"{work}/out/*.raw"):
    os.remove(f)
pairs, rows = [], []
for line in open(f"{out}/conversion-report.txt"):
    m = re.match(r"(\S.*?)\.XML  <- (.*)$", line.rstrip("\r\n"))
    if not m:
        continue
    rel, src = m.groups()
    folder, name = rel.split("/", 1)
    label = re.sub(r"[^A-Za-z0-9]", "_", rel)
    pairs += [label, os.path.join(packs[folder], src)]
    x = open(f"{out}/KITS/{os.environ.get('KITS_FOLDER', 'Elixir Drums')}/{rel}.XML").read()
    for s in re.findall(r"<sound(.*?)</sound>", x, re.S):
        row = re.search(r'name="([^"]*)"', s).group(1).replace(" ", "")
        hx = re.search(r'elixir="([0-9A-F]+)"', s).group(1)
        tr = int(re.search(r'osc1\s+type="elixir"\s+transpose="(-?\d+)"', s).group(1))
        pw = int(re.search(r'oscAPulseWidth="(0x[0-9A-F]+)"', s).group(1), 16)
        wi = int(re.search(r'oscAWavetablePosition="(0x[0-9A-F]+)"', s).group(1), 16)
        wi -= 2**32 if wi >= 2**31 else 0
        d = pw / 2 / 2**30 * 127; t = (wi / 2 + 2**30) / 2**31 * 127   # controlsFromParams
        d = round(d) if abs(d - round(d)) < 0.002 else d
        t = round(t) if abs(t - round(t)) < 0.002 else t
        rows.append(f"{label}__{row} {hx} {d} {t} {tr}")
subprocess.run(["qemu-arm", f"{BIN}/kitref", str(BLOCKS)] + pairs, cwd=work, check=True)
subprocess.run(["qemu-arm", f"{BIN}/port_kit", str(BLOCKS)], cwd=work, input="\n".join(rows) + "\n", text=True, check=True)
worst, n_exact, n = [], 0, 0
for r in sorted(glob.glob(f"{work}/out/ref_*.raw")):
    name = os.path.basename(r)[4:-4]
    a = np.fromfile(r, dtype=np.int16).astype(float)
    b = np.fromfile(f"{work}/out/port_{name}.raw", dtype=np.int16).astype(float)
    k = min(len(a), len(b)); a, b = a[:k], b[:k]
    same = np.mean(a == b) * 100
    sig = np.sqrt(np.mean(a**2)) + 1e-9
    snr = 20 * np.log10(sig / (np.sqrt(np.mean((a - b)**2)) + 1e-9))
    n += 1; n_exact += same == 100
    worst.append((snr, same, name, int(np.max(np.abs(a))), int(np.max(np.abs(b))), int(np.max(np.abs(a - b)))))
worst.sort()
print(f"{n} rows, {n_exact} bit-identical")
for snr, same, name, pa, pb, md in worst[:int(os.environ.get("SHOW", "25"))]:
    print(f"{name:55s} identical {same:6.2f}%  SNR {snr:6.1f} dB  peak {pa:6d}/{pb:6d}  max|d| {md}")
