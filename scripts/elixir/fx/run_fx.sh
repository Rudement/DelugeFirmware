#!/bin/bash
# Elixir Drums: render the FX scenarios through Erica Synths' ORIGINAL LXR-02 FX bus code and through
# the port, both cross-compiled for ARM and run under QEMU, and compare sample by sample.
#   LXR=/path/to/lxr-desktop-app ./scripts/elixir/fx/run_fx.sh
#   REFFLAGS=-ffp-contract=off PORTFLAGS=-ffp-contract=off   no fused multiply-adds on either side
#      (the Deluge's Cortex-A9 has none): all scenarios bit for bit. With the compiler's default
#      contraction the two sides fuse different expressions and pingpong_change is +-1 in places.
#   PORTFLAGS="-ffast-math -mcpu=cortex-a9" PORTFPU=neon   build the port the way the Deluge does
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
DELUGE_SRC="${DELUGE_SRC:-$HERE/../../../src/deluge}"
: "${LXR:?set LXR to a checkout of erica-synths/lxr-desktop-app}"
L="$LXR/Core"
D="$L/Src/Soundengine/DSPAudio"
WORK="${WORK:-${TMPDIR:-/tmp}/elixir-fx-verify}"
mkdir -p "$WORK/out"
cd "$WORK"

arm-linux-gnueabihf-gcc -O2 -std=gnu11 -march=armv7-a -mfpu=vfpv4 -mfp16-format=ieee -mfloat-abi=hard -w $REFFLAGS \
	-I"$HERE/stubs" -I"$HERE" -I"$L/Inc" -I"$HERE/../ref_stubs" \
	-include "$HERE/../ref_stubs/stm32f7xx_hal.h" -include "$HERE/stubs/fx_extra.h" \
	"$HERE/ref_fx.c" "$L/Src/Soundengine/FxBus.c" "$D/FX/Distortion.c" "$D/FX/Ringmod.c" "$D/FX/Compressor.c" \
	"$D/FX/Delay.c" "$D/FX/FxRamBuffer.c" "$D/1PoleLp.c" "$D/Oscillator.c" "$D/wavetable.c" -lm -static -o ref_fx

arm-linux-gnueabihf-g++ -O2 $PORTFLAGS -std=gnu++20 -march=armv7-a -mfpu=${PORTFPU:-vfpv4} -mfloat-abi=hard \
	-DPLACE_SDRAM_RODATA= -DELIXIR_SAMPLE_RATE=44140.0f -DELIXIR_TEST_HOOKS \
	-I"$DELUGE_SRC" -I"$HERE" "$HERE/port_fx.cpp" "$DELUGE_SRC/dsp/elixir/elixir_fx.cpp" \
	"$DELUGE_SRC/dsp/elixir/elixir_voice.cpp" "$DELUGE_SRC/dsp/elixir/elixir_tables.cpp" -static -o port_fx

rm -f out/*.raw
qemu-arm ./ref_fx
qemu-arm ./port_fx
python3 - <<'PY'
import glob, os
import numpy as np
for ref in sorted(glob.glob('out/ref_*.raw')):
    name = os.path.basename(ref)[4:-4]
    a = np.fromfile(ref, dtype=np.int16).astype(np.int64)
    b = np.fromfile('out/port_%s.raw' % name, dtype=np.int16).astype(np.int64)
    d = np.abs(a - b)
    first = int(np.argmax(d > 0)) // 2 if d.any() else -1
    sig = float(np.sum(a.astype(float) ** 2)); err = float(np.sum((a - b).astype(float) ** 2))
    snr = 10 * np.log10(sig / err) if err > 0 else float('inf')
    print('%-16s peak %6d  identical %6.2f%%  max|d| %5d  first diff @%d  SNR %s' % (
        name, int(np.abs(a).max()), 100.0 * np.mean(d == 0), int(d.max()), first,
        'exact' if err == 0 else '%.1f dB' % snr))
PY
