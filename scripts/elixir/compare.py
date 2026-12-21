import numpy as np, glob, os, math
for r in sorted(glob.glob('out/ref_*.raw')):
    name = os.path.basename(r)[4:-4]
    a = np.fromfile(r, dtype=np.int16).astype(np.float64)
    b = np.fromfile(f'out/port_{name}.raw', dtype=np.int16).astype(np.float64)
    n = min(len(a), len(b))
    a, b = a[:n], b[:n]
    exact = np.mean(a == b) * 100
    err = a - b
    sig = np.sqrt(np.mean(a**2)) + 1e-9
    snr = 20*math.log10(sig / (np.sqrt(np.mean(err**2)) + 1e-9))
    first = int(np.argmax(a != b)) if np.any(a != b) else -1
    print(f'{name:16s} peak ref {int(np.max(np.abs(a))):6d} port {int(np.max(np.abs(b))):6d}  identical {exact:6.2f}%  SNR {snr:7.1f} dB  first diff @{first}  max|d| {int(np.max(np.abs(err)))}')
