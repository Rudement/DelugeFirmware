/* Renders the FX scenarios through Erica's ORIGINAL LXR-02 FX bus code (compiled for ARM, run under
 * QEMU), setting parameters the way its MIDI parser does. One raw int16 stereo file per scenario. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "fx_scenarios.h"
#include "Soundengine/FxBus.h"

static uint32_t rng = 0x2545F491u;
uint32_t GetRngValue(void) { uint32_t x = rng; x ^= x << 13; x ^= x >> 17; x ^= x << 5; rng = x; return x; }
uint32_t HAL_RNG_GetRandomNumber(RNG_HandleTypeDef* h) { (void)h; return GetRngValue(); }
float midiParser_calcDetune(uint8_t value) { /* MidiParser.c */
	float frac = (value/127.f -0.5f); float cent = 1; cent += frac*(1.0594630943592952645618252949463f - 1); return cent; }

static void setP(int idx, int v) { FxBus_setParameter(idx, v / 127.f); }

int main(void) {
	short* in = malloc(sizeof(short) * 2 * FX_FRAMES);
	short* out = malloc(sizeof(short) * 2 * FX_FRAMES);
	fxTestInput(in, FX_FRAMES);
	for (int s = 0; s < kNumFxScenarios; s++) {
		const FxScenario* sc = &kFxScenarios[s];
		memset(&fxBus, 0, sizeof fxBus);
		memset(FX_BUFFER, 0, sizeof(FX_BUFFER));
		FxBus_init();
		/* MidiParser.c, in parameter order */
		fxBus.fxType = sc->type; FxBus_updateParameter();
		fxBus.audioRouting = 0;
		fxBus.dryWet = sc->amount / 100.f;
		fxBus.distortion.distortionType = sc->distType;
		setP(0, sc->p1); setP(1, sc->p2); setP(2, sc->p3); setP(3, sc->p4);
		Compressor_setRatio(&fxBus.compressor, sc->ratio);
		Ringmod_setWave(&fxBus.ringmod, sc->wave);
		fxBus.delay.delayType = sc->delayType;

		memset(out, 0, sizeof(short) * 2 * FX_FRAMES);
		for (int f = 0; f < FX_FRAMES; f += FX_BLOCK) {
			if (sc->p1b >= 0 && f == (sc->changeAt / FX_BLOCK) * FX_BLOCK) setP(0, sc->p1b);
			short block[2 * FX_BLOCK];
			memcpy(block, in + 2 * f, sizeof block);
			FxBus_process(block, out + 2 * f, out + 2 * f + 1, out + 2 * f, out + 2 * f + 1, FX_BLOCK);
		}
		char path[128];
		snprintf(path, sizeof path, "out/ref_%s.raw", sc->name);
		FILE* fp = fopen(path, "wb"); fwrite(out, sizeof(short), 2 * FX_FRAMES, fp); fclose(fp);
	}
	puts("ref done");
	return 0;
}
