// kitref, port side: renders converted kit rows (from stdin: <label> <hex> <decay> <tone> <transpose>)
// through the Elixir voice, built like the scenario harness's port (LXR note table, 44140 Hz), with
// the modulation slots cleared to match kitref_main.c.
#include "dsp/elixir/elixir_voice.h"
#include "Soundengine/MIDI/MidiNoteNumbers.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
using namespace deluge::dsp::elixir;
static int gShift = 0;
float elixirTestNoteFreq(int32_t n) { n += gShift; n = n < 0 ? 0 : n > 127 ? 127 : n; return MidiNoteFrequencies[n]; }
int main(int argc, char** argv) {
	const int numBlocks = atoi(argv[1]);
	char label[256], hex[1024]; float decay, tone; int transpose;
	while (scanf("%255s %1023s %f %f %d", label, hex, &decay, &tone, &transpose) == 5) {
		uint8_t bytes[200]; int n = strlen(hex) / 2;
		for (int i = 0; i < n; i++) { unsigned v; sscanf(hex + 2 * i, "%2x", &v); bytes[i] = v; }
		Patch p; patchFromBytes(p, bytes + 1, n - 1);
		for (Mod& m : p.mods) m = Mod{};
		Controls c; c.decay = decay; c.tone = tone;
		gShift = transpose;
		const double f = 440.0 * std::pow(2.0, ((60 + transpose) - 69) / 12.0);
		const auto inc = static_cast<uint32_t>(std::llround(f * 4294967296.0 / ELIXIR_SAMPLE_RATE));
		Voice v; v.trigger(p, c, 100);
		char path[512]; snprintf(path, sizeof path, "out/port_%s.raw", label);
		FILE* fo = fopen(path, "wb");
		int32_t buf[64]; int16_t o[64]; bool active = true;
		for (int b = 0; b < numBlocks; b++) {
			if (active) active = v.render(buf, 64, inc, p, c); else memset(buf, 0, sizeof buf);
			for (int i = 0; i < 64; i++) o[i] = buf[i];
			fwrite(o, 2, 64, fo);
		}
		fclose(fo);
	}
}
