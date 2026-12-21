// Renders the FX scenarios through the Deluge port (dsp/elixir/elixir_fx.cpp). See ref_fx.c.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "dsp/elixir/elixir_fx.h"
extern "C" {
#include "fx_scenarios.h"
}
using namespace deluge::dsp::elixir;
float elixirTestNoteFreq(int32_t) { return 0; } // the voice code wants it; the FX bus never calls it

int main() {
	auto* in = static_cast<short*>(std::malloc(sizeof(short) * 2 * FX_FRAMES));
	auto* out = static_cast<short*>(std::malloc(sizeof(short) * 2 * FX_FRAMES));
	fxTestInput(in, FX_FRAMES);
	for (int s = 0; s < kNumFxScenarios; s++) {
		const FxScenario& sc = kFxScenarios[s];
		auto* bus = new FxBus();
		FxSettings set;
		set.type = sc.type; set.amount = sc.amount;
		set.p[0] = sc.p1; set.p[1] = sc.p2; set.p[2] = sc.p3; set.p[3] = sc.p4;
		set.distType = sc.distType; set.ratio = sc.ratio; set.wave = sc.wave; set.delayType = sc.delayType;
		bus->apply(set);
		std::memset(out, 0, sizeof(short) * 2 * FX_FRAMES);
		for (int f = 0; f < FX_FRAMES; f += FX_BLOCK) {
			if (sc.p1b >= 0 && f == (sc.changeAt / FX_BLOCK) * FX_BLOCK) {
				set.p[0] = sc.p1b;
				bus->apply(set);
			}
			bus->process(in + 2 * f, out + 2 * f, FX_BLOCK);
		}
		char path[128];
		std::snprintf(path, sizeof path, "out/port_%s.raw", sc.name);
		FILE* fp = std::fopen(path, "wb"); std::fwrite(out, sizeof(short), 2 * FX_FRAMES, fp); std::fclose(fp);
		delete bus;
	}
	std::puts("port done");
	return 0;
}
