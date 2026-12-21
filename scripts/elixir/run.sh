#!/bin/bash
# Elixir Drums: render the test scenarios through Erica Synths' ORIGINAL LXR-02 voice code and
# through the port, both cross-compiled for ARM and run under QEMU, and compare sample by sample.
#
# Needs: arm-linux-gnueabihf-gcc/g++, qemu-arm, python3 + numpy, and a checkout of
# https://github.com/erica-synths/lxr-desktop-app.
#
#   LXR=/path/to/lxr-desktop-app ./scripts/elixir/run.sh
#   ONLY=kick_init OVR=transType=2,transLevel=100 LXR=... ./scripts/elixir/run.sh
#   C64=1 ...   render the port in whole 64-sample blocks (only matters for noise-on-noise patches,
#               where the random numbers are drawn in a different order)
#   PORTFLAGS="-ffast-math -funsafe-math-optimizations"   build the port the way the Deluge does
#   PORTFPU=neon-vfpv4   use NEON, as the Deluge does (fast division: within an LSB, not bit for bit)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
DELUGE_SRC="${DELUGE_SRC:-$HERE/../../src/deluge}"
: "${LXR:?set LXR to a checkout of erica-synths/lxr-desktop-app}"
L="$LXR/Core"
D="$L/Src/Soundengine/DSPAudio"
WORK="${WORK:-${TMPDIR:-/tmp}/elixir-verify}"
mkdir -p "$WORK/out"
cd "$WORK"
cp "$HERE/compare.py" .

arm-linux-gnueabihf-gcc -O2 -std=gnu11 -march=armv7-a -mfpu=vfpv4 -mfloat-abi=hard -w \
	-I"$HERE/ref_stubs" \
	-include "$HERE/ref_stubs/Soundengine/DSPAudio/lfo.h" \
	-include "$HERE/ref_stubs/Soundengine/DSPAudio/modulationNode.h" \
	-include "$HERE/ref_stubs/Soundengine/DSPAudio/random.h" \
	-include "$HERE/ref_stubs/Soundengine/MIDI/MidiParser.h" \
	-include "$HERE/ref_stubs/Soundengine/FxBus.h" \
	-include "$HERE/ref_stubs/IO/adcPots.h" \
	-I"$L/Inc" -I"$HERE" "$HERE/ref_main.c" \
	"$D/DrumVoice.c" "$D/Snare.c" "$D/CymbalVoice.c" "$D/HiHat.c" "$D/Oscillator.c" "$D/ResonantFilter.c" \
	"$D/SlopeEg2.c" "$D/Decay.c" "$D/snapEg.c" "$D/transientGenerator.c" "$D/distortion.c" "$D/1PoleLp.c" \
	"$D/wavetable.c" "$D/transientTables.c" -lm -static -o ref_lxr

# ELIXIR_SAMPLE_RATE: the LXR's 44140 Hz, so both sides compute the same phase increments.
# ELIXIR_TEST_HOOKS: the port takes its note frequencies from the LXR's own table.
arm-linux-gnueabihf-g++ -O2 $PORTFLAGS -std=gnu++20 -march=armv7-a -mfpu=${PORTFPU:-vfpv4} -mfloat-abi=hard \
	-DPLACE_SDRAM_RODATA= -DELIXIR_SAMPLE_RATE=44140.0f -DELIXIR_TEST_HOOKS \
	-I"$L/Inc" -I"$DELUGE_SRC" -I"$HERE" "$HERE/port_main.cpp" \
	"$DELUGE_SRC/dsp/elixir/elixir_voice.cpp" "$DELUGE_SRC/dsp/elixir/elixir_tables.cpp" -static -o port_elixir

rm -f out/*.raw
qemu-arm ./ref_lxr | grep -v "^ref" || true
qemu-arm ./port_elixir | grep -v "^port" || true
python3 compare.py
