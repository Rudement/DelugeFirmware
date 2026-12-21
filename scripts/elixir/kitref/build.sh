#!/bin/bash
# Build the kit-level reference (see kitref_main.c). LXR=/path/to/lxr-desktop-app OUT=binary
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
L="$LXR/Core"; D="$L/Src/Soundengine/DSPAudio"; S="$HERE/../ref_stubs"
sed '1,7d' "$HERE/cc_handler.c" > "$HERE/cc_handler_body.c"
arm-linux-gnueabihf-gcc -O2 -std=gnu11 -march=armv7-a -mfpu=vfpv4 -mfloat-abi=hard -w -I"$HERE/stubs" -I"$S" \
 -include "$HERE/stubs/Soundengine/DSPAudio/lfo.h" -include "$HERE/stubs/Soundengine/DSPAudio/modulationNode.h" \
 -include "$S/Soundengine/DSPAudio/random.h" -include "$S/Soundengine/MIDI/MidiParser.h" -include "$S/Soundengine/FxBus.h" \
 -include "$S/IO/adcPots.h" -I"$L/Inc" -I"$HERE" "$HERE/kitref_main.c" "$D/DrumVoice.c" "$D/Snare.c" "$D/CymbalVoice.c" \
 "$D/HiHat.c" "$D/Oscillator.c" "$D/ResonantFilter.c" "$D/SlopeEg2.c" "$D/Decay.c" "$D/snapEg.c" "$D/transientGenerator.c" \
 "$D/distortion.c" "$D/1PoleLp.c" "$D/wavetable.c" "$D/transientTables.c" -lm -static -o "$OUT"
