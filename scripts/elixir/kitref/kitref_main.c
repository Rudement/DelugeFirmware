/* kitref: load an LXR kit (.SND) into Erica Synths' ORIGINAL voice code through its own MIDI
 * parser (midiParser_ccHandler, extracted verbatim into cc_handler_body.c), strike each voice once
 * at velocity 100, run the mixer's per-voice decimation, and write out/ref_<kit>_<row>.raw.
 * Modulation (LFOs, velocity modulators) is left out on both sides of this check; the scenario
 * harness covers it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "Soundengine/DSPAudio/DrumVoice.h"
#include "Soundengine/DSPAudio/Snare.h"
#include "Soundengine/DSPAudio/CymbalVoice.h"
#include "Soundengine/DSPAudio/HiHat.h"
#include "Soundengine/MIDI/valueShaper.h"
#include "Soundengine/MIDI/MidiMessages.h"
#include "Soundengine/DSPAudio/SlopeEg2.h"
#include "Soundengine/DSPAudio/Decay.h"
#include "Soundengine/DSPAudio/ResonantFilter.h"
#include "Soundengine/DSPAudio/distortion.h"
#include "Soundengine/DSPAudio/transientGenerator.h"

ModulationNode velocityModulators[6];
static uint32_t rng = 0x2545F491u;
uint32_t GetRngValue(void) { uint32_t x = rng; x ^= x << 13; x ^= x >> 17; x ^= x << 5; rng = x; return x; }

/* what the parser touches outside the voices */
static uint16_t midiParser_activeNrpnNumber;
uint8_t midiParser_originalCcValues[0xff];
uint8_t mixer_audioRouting[6];
float mixer_decimation_rate[7];
#define SEMITONE_UP 1.0594630943592952645618252949463f
#define PITCH_AMOUNT_FACTOR 32
static void midiParser_ccHandler(MidiMsg msg, uint8_t updateOriginalValue, uint8_t isFloatModulator, float v);
#include "kitref_extra_stubs.h"
#include "cc_handler_body.c"

static void row(const char* kit, const char* rowName, int voice, int open, int numBlocks, const uint8_t* params) {
	char path[512]; snprintf(path, sizeof path, "out/ref_%s__%s.raw", kit, rowName);
	FILE* f = fopen(path, "wb");
	int16_t buf[64]; float cnt = 0; int16_t held = 0;
	switch (voice) {
	case 0: case 1: case 2: Drum_trigger(voice, 100, 60); break;
	case 3: Snare_trigger(100, 60); break;
	case 4: Cymbal_trigger(100, 60); break;
	default: HiHat_trigger(100, open, 60); break;
	}
	for (int b = 0; b < numBlocks; b++) {
		switch (voice) {
		case 0: case 1: case 2: SVF_recalcFreq(&voiceArray[voice].filter); calcDrumVoiceAsync(voice); calcDrumVoiceSyncBlock(voice, buf, 64); break;
		case 3: SVF_recalcFreq(&snareVoice.filter); Snare_calcAsync(); Snare_calcSyncBlock(buf, 64); break;
		case 4: SVF_recalcFreq(&cymbalVoice.filter); Cymbal_calcAsync(); Cymbal_calcSyncBlock(buf, 64); break;
		default: SVF_recalcFreq(&hatVoice.filter); HiHat_calcAsync(); HiHat_calcSyncBlock(buf, 64); break;
		}
		/* mixer.c mixer_decimateBlock */
		const int v = voice > 5 ? 5 : voice;
		float phaseInc = mixer_decimation_rate[v] * mixer_decimation_rate[6];
		for (int i = 0; i < 64; i++) { cnt += phaseInc; if (cnt >= 1.f) { cnt -= 1.f; held = buf[i]; } buf[i] = held; }
		fwrite(buf, 2, 64, f);
	}
	fclose(f);
}

int main(int argc, char** argv) {
	/* args: numBlocks then pairs of <kit label> <.SND path> */
	const int numBlocks = atoi(argv[1]);
	for (int a = 2; a + 1 < argc; a += 2) {
		FILE* f = fopen(argv[a + 1], "rb"); if (!f) { perror(argv[a + 1]); continue; }
		uint8_t data[8 + 256] = {0}; fread(data, 1, sizeof data, f); fclose(f);
		const uint8_t* params = data + 8;
		static const char* names[] = {"Drum1", "Drum2", "Drum3", "Snare", "Cymbal", "ClosedHat", "OpenHat"};
		for (int r = 0; r < 7; r++) {
			rng = 0x2545F491u;
			memset(voiceArray, 0, sizeof voiceArray); memset(&snareVoice, 0, sizeof snareVoice);
			memset(&cymbalVoice, 0, sizeof cymbalVoice); memset(&hatVoice, 0, sizeof hatVoice);
			initDrumVoice(); Snare_init(); Cymbal_init(); HiHat_init();
			for (int i = 0; i < 7; i++) mixer_decimation_rate[i] = 1;
			/* the kit, parameter by parameter, as the front panel sends it on load */
			for (int p = 1; p < 247; p++) {
				MidiMsg m;
				if (p < 128) { m.status = MIDI_CC; m.data1 = (p + 1) & 0x7f; }
				else { m.status = MIDI_CC2; m.data1 = p - 128; }
				m.data2 = params[p];
				midiParser_ccHandler(m, 1, 0, 0.f);
			}
			/* the smoothers the LXR has had running since the kit loaded */
			for (int i = 0; i < 3; i++) {
				voiceArray[i].FaderVolumeFilter.b = 1; voiceArray[i].MixerPageFilter[0].b = voiceArray[i].vol;
				voiceArray[i].distortion.DriveParamFilter.b = voiceArray[i].distortion.shape;
			}
			snareVoice.FaderVolumeFilter.b = 1; cymbalVoice.FaderVolumeFilter.b = 1; hatVoice.FaderVolumeFilter.b = 1;
			if (getenv("DUMP") && r == 4) {
				CymbalVoice* v = &cymbalVoice;
				printf("cym %s: wave %d/%d/%d midi %04x %04x %04x fm %g %g vol %g volMod %d filt type %d f %g q %g drive %g dist %g decay %g attack %g slope %g repeat %d trans %d %g %g pwm %g dec %g\n", argv[a],
				       v->osc.waveform, v->modOsc.waveform, v->modOsc2.waveform, v->osc.midiFreq, v->modOsc.midiFreq, v->modOsc2.midiFreq,
				       v->fmModAmount1, v->fmModAmount2, v->vol, v->volumeMod, v->filterType, v->filter.f, v->filter.q, v->filter.drive,
				       v->distortion.shape, (double)v->oscVolEg.decay, (double)v->oscVolEg.attack, (double)v->oscVolEg.slope, v->oscVolEg.repeat,
				       v->transGen.waveform, v->transGen.volume, v->transGen.pitch, v->pwm, mixer_decimation_rate[4]);
			}
			row(argv[a], names[r], r < 6 ? r : 5, r == 6, numBlocks, params);
		}
	}
	return 0;
}
