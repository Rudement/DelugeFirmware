// Renders the same scenarios through the Elixir port.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "dsp/elixir/elixir_voice.h"
extern "C" {
#include "scenarios.h"
}
using namespace deluge::dsp::elixir;
#include "Soundengine/MIDI/MidiNoteNumbers.h"
static int gShift = 0;
float elixirTestNoteFreq(int32_t n) { n += gShift; n = n < 0 ? 0 : n > 127 ? 127 : n; return MidiNoteFrequencies[n]; }

int main() {
	for (int n = 0; n < kNumScenarios; n++) {
		Scenario sc = kScenarios[n]; applyOverrides(&sc); const Scenario& s = sc; if (getenv("ONLY") && strcmp(getenv("ONLY"), s.name)) continue;
		const auto model = static_cast<Model>(s.model);
		const int ref = referenceNoteFor(model);
		Patch p = Patch::defaultsFor(model);
		p.wave = s.wave; p.pwm = s.pwm; p.attack = s.attack; p.slope = s.slope; p.repeat = s.repeat;
		p.pitchDecay = s.pitchDecay; p.pitchSlope = s.pitchSlope; p.pitchMod = s.pitchMod;
		p.modWave = s.modWave; p.fmRatio = s.modCoarse - s.coarse; p.fmAmount = s.fmAmount; p.mixMode = s.mixMode;
		p.noiseFreq = s.noiseFreq;
		p.mod1Wave = s.mod1Wave; p.mod1Ratio = s.mod1Coarse - s.coarse; p.mod2Wave = s.mod2Wave;
		p.mod2Ratio = s.mod2Coarse - s.coarse; p.mod2Gain = s.mod2Gain;
		p.transientType = s.transType; p.transientLevel = s.transLevel; p.transientPitch = s.transPitch;
		p.filterType = s.filterType; p.cutoff = s.cutoff; p.resonance = s.reso; p.filterDrive = s.filterDrive;
		p.drive = s.drive;
		p.fine = s.fine; p.level = s.vol; p.velocityMod = s.veloMod; p.decimation = s.decim; p.decimationAll = s.decimAll;
		if (s.lfoTgt) {
			Mod& m = p.mods[0];
			static const Target kT[] = {Target::None, Target::Cutoff, Target::Coarse, Target::Volume, Target::Drive};
			m.source = Mod::kLfo; m.target = static_cast<uint8_t>(kT[s.lfoTgt]); m.orig = s.coarse;
			m.amount = s.lfoAmt; m.wave = s.lfoWave; m.freq = s.lfoFreq; m.sync = s.lfoSync; m.offset = s.lfoOff;
			m.retrigger = s.lfoRetrig;
		}
		p.sanitise();
		Controls c;
		c.decay = s.decay;
		c.bpm = s.bpm;
		c.tone = s.model == 0 ? s.pitchMod : s.model == 1 ? s.mix : s.mod1Gain;
		// Deluge note that makes this model's reference land on the scenario's coarse note
		const double f = 440.0 * std::pow(2.0, ((60 + s.coarse - ref) - 69) / 12.0);
		const auto phaseInc = static_cast<uint32_t>(std::llround(f * 4294967296.0 / ELIXIR_SAMPLE_RATE));
		gShift = s.coarse - ref;
		Voice v;
		v.trigger(p, c, s.velo);
		char path[256];
		std::snprintf(path, sizeof path, "out/port_%s.raw", s.name);
		FILE* fo = std::fopen(path, "wb");
		int32_t buf[64];
		int16_t o[64];
		// odd chunk sizes on purpose: the port must not care how the Deluge slices its renders
		const int chunks[] = {64, 7, 57, 1, 63, 32, 32, 13, 51};
		const int chunks64[] = {64, 64, 64, 64, 64, 64, 64, 64, 64};
		const int* ch = getenv("C64") ? chunks64 : chunks;
		int total = s.numBlocks * 64, done = 0, ci = 0;
		bool active = true;
		while (done < total) {
			if (s.retriggerBlock && done == s.retriggerBlock * 64) { v.trigger(p, c, s.velo); active = true; }
			int want = ch[ci++ % 9];
			if (s.retriggerBlock && done < s.retriggerBlock * 64 && done + want > s.retriggerBlock * 64)
				want = s.retriggerBlock * 64 - done;
			if (want > total - done) want = total - done;
			c.clock = done;
			if (active) active = v.render(buf, want, phaseInc, p, c);
			else for (int i = 0; i < want; i++) buf[i] = 0;
			if (getenv("DUMP") && done < 64 * 3) { std::printf("[%d] ", done + want); v.debugDump(); }
			for (int i = 0; i < want; i++) o[i] = static_cast<int16_t>(buf[i]);
			std::fwrite(o, 2, want, fo);
			done += want;
		}
		std::fclose(fo);
		std::printf("port %s%s\n", s.name, active ? "" : " (finished)");
	}
}
