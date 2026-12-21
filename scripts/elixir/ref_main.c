/* Renders the scenarios through Erica's ORIGINAL LXR-02 voice code (compiled for ARM, run under
 * QEMU), setting parameters exactly the way the LXR's MIDI parser does. Output: one raw int16 file
 * per scenario. */
#include <stdio.h>
#include <string.h>
#include "scenarios.h"
#include "Soundengine/DSPAudio/DrumVoice.h"
#include "Soundengine/DSPAudio/Snare.h"
#include "Soundengine/DSPAudio/CymbalVoice.h"
#include "Soundengine/DSPAudio/HiHat.h"
#include "Soundengine/MIDI/valueShaper.h"

ModulationNode velocityModulators[6];
static uint32_t rng = 0x2545F491u;
uint32_t GetRngValue(void) { uint32_t x = rng; x ^= x << 13; x ^= x >> 17; x ^= x << 5; rng = x; return x; }
uint32_t HAL_RNG_GetRandomNumber(RNG_HandleTypeDef* h) { (void)h; return GetRngValue(); }
float midiParser_calcDetune(uint8_t value) { /* MidiParser.c */
	float frac = (value/127.f -0.5f); float cent = 1; cent += frac*(1.0594630943592952645618252949463f - 1); return cent; }

static float pitchModAmount(int v) { const float val = v / 127.f; return val * val * 32; }
static void setFilter(ResonantFilter* f, uint8_t* type, const Scenario* s) {
	SVF_directSetFilterValue(f, valueShaperF2F(s->cutoff / 127.f, -0.9f));
	SVF_setReso(f, s->reso / 127.f);
	SVF_setDrive(f, s->filterDrive / 127.f);
	*type = s->filterType + 1;
}
static void setTrans(TransientGenerator* t, const Scenario* s) {
	transient_setWaveform(t, s->transType);
	t->volume = s->transLevel / 127.f;
	t->pitch = 1.f + ((s->transPitch / 33.9f) - 0.75f);
}

#include "ref_lfo.h"
/* One LFO on the voice, the way the mixer runs it: lfo_calc, then modNode_updateValue's
 * orig + amount * bipolar, then what midiParser_ccHandler does for that parameter. */
static RefLfo lfo;
static float decimCnt; static int16_t decimHeld;
static void lfoSetup(const Scenario* s) {
	memset(&lfo, 0, sizeof lfo); lfo.modNodeValue = 1; lfo.waveform = s->lfoWave; lfo.sync = s->lfoSync;
	lfo.phaseOffset = (s->lfoOff / 127.f) * 0xffffffff; refBpm = s->bpm; lfo_setFreq(&lfo, s->lfoFreq / 127.f);
	decimCnt = 0; decimHeld = 0;
}
static void lfoTrigger(const Scenario* s) { if (s->lfoRetrig) lfo.phase = lfo.phaseOffset; }
static void lfoBlock(const Scenario* s, ResonantFilter* filter, OscInfo* osc, float* vol, Distortion* dist) {
	if (!s->lfoTgt) return;
	const float val = lfo_calc(&lfo);
	const int orig = s->lfoTgt == 1 ? s->cutoff : s->lfoTgt == 2 ? s->coarse : s->lfoTgt == 3 ? s->vol : s->drive;
	float newValue = orig / 127.f + (s->lfoAmt / 127.f) * (val * 2.f - 1.f);
	newValue = newValue < 0.f ? 0 : newValue > 1.f ? 1.f : newValue;
	const uint8_t itg = newValue * 127;
	switch (s->lfoTgt) {
	case 1: SVF_directSetFilterValue(filter, valueShaperF2F(newValue, -0.9f)); break;
	case 2: osc->midiFreq &= 0x00ff; osc->midiFreq |= itg << 8; osc_recalcFreq(osc); break;
	case 3: *vol = newValue; break;
	case 4: setDistortionShape(dist, newValue); break;
	}
}
static void decimate(const Scenario* s, int16_t* buf) {
	ref_decimateBlock(valueShaperF2F(s->decim / 127.f, -0.7f), valueShaperF2F(s->decimAll / 127.f, -0.7f), &decimCnt, &decimHeld, buf);
}

int main(void) {
	for (int n = 0; n < kNumScenarios; n++) {
		Scenario sc = kScenarios[n]; applyOverrides(&sc); const Scenario* s = &sc; if (getenv("ONLY") && strcmp(getenv("ONLY"), s->name)) continue;
		rng = 0x2545F491u;
		memset(voiceArray, 0, sizeof voiceArray); memset(&snareVoice, 0, sizeof snareVoice); memset(&cymbalVoice, 0, sizeof cymbalVoice); memset(&hatVoice, 0, sizeof hatVoice);
		initDrumVoice(); Snare_init(); Cymbal_init(); HiHat_init();
		int16_t buf[64];
		char path[256];
		snprintf(path, sizeof path, "out/ref_%s.raw", s->name);
		FILE* f = fopen(path, "wb");
		lfoSetup(s);
		switch (s->model) {
		case 0: {
			DrumVoice* v = &voiceArray[0];
			v->osc.waveform = s->wave; v->modOsc.waveform = s->modWave;
			v->osc.midiFreq = (s->coarse << 8) | s->fine; v->modOsc.midiFreq = (s->modCoarse << 8) | 64;
			slopeEg2_setAttack(&v->oscVolEg, s->attack, 0); slopeEg2_setDecay(&v->oscVolEg, s->decay, 0);
			slopeEg2_setSlope(&v->oscVolEg, s->slope);
			DecayEg_setDecay(&v->oscPitchEg, s->pitchDecay); DecayEg_setSlope(&v->oscPitchEg, s->pitchSlope);
			v->egPitchModAmount = pitchModAmount(s->pitchMod);
			v->fmModAmount = s->fmAmount / 127.f; v->mixOscs = s->mixMode != 0; v->volumeMod = s->veloMod; v->vol = s->vol / 127.f;
			setFilter(&v->filter, &v->filterType, s);
			setDistortionShape(&v->distortion, s->drive / 127.f);
			setTrans(&v->transGen, s); v->pwm = s->pwm / 127.f;
			v->FaderVolumeFilter.b = 1; v->MixerPageFilter[0].b = v->vol; v->distortion.DriveParamFilter.b = v->distortion.shape;
			Drum_trigger(0, s->velo, 60); lfoTrigger(s);
			for (int b = 0; b < s->numBlocks; b++) {
				if (s->retriggerBlock && b == s->retriggerBlock) { Drum_trigger(0, s->velo, 60); lfoTrigger(s); }
				lfoBlock(s, &v->filter, &v->osc, &v->vol, &v->distortion); SVF_recalcFreq(&v->filter); calcDrumVoiceAsync(0); calcDrumVoiceSyncBlock(0, buf, 64); decimate(s, buf);
				if (getenv("DUMP") && b < 3) printf("[%d] osc phase %u inc %u fmMod %.9g pitchMod %.9g freq %.9g | mod phase %u inc %u freq %.9g | fmAmt %.9g\n", (b+1)*64, v->osc.phase, v->osc.phaseInc, v->osc.fmMod, v->osc.pitchMod, v->osc.freq, v->modOsc.phase, v->modOsc.phaseInc, v->modOsc.freq, v->fmModAmount);
				fwrite(buf, 2, 64, f);
			}
			break;
		}
		case 1: {
			SnareVoice* v = &snareVoice;
			v->osc.waveform = s->wave; v->osc.midiFreq = (s->coarse << 8) | s->fine;
			v->noiseOsc.freq = s->noiseFreq / 127.f * 22000;
			v->mix = s->mix / 127.f;
			slopeEg2_setAttack(&v->oscVolEg, s->attack, 0); slopeEg2_setDecay(&v->oscVolEg, s->decay, 0);
			slopeEg2_setSlope(&v->oscVolEg, s->slope); v->oscVolEg.repeat = s->repeat;
			DecayEg_setDecay(&v->oscPitchEg, s->pitchDecay); DecayEg_setSlope(&v->oscPitchEg, s->pitchSlope);
			v->egPitchModAmount = pitchModAmount(s->pitchMod);
			v->volumeMod = s->veloMod; v->vol = s->vol / 127.f;
			setFilter(&v->filter, &v->filterType, s);
			setDistortionShape(&v->distortion, s->drive / 127.f);
			setTrans(&v->transGen, s); v->pwm = s->pwm / 127.f;
			v->FaderVolumeFilter.b = 1;
			Snare_trigger(s->velo, 60); lfoTrigger(s);
			for (int b = 0; b < s->numBlocks; b++) {
				lfoBlock(s, &v->filter, &v->osc, &v->vol, &v->distortion); SVF_recalcFreq(&v->filter); Snare_calcAsync(); Snare_calcSyncBlock(buf, 64); decimate(s, buf);
				fwrite(buf, 2, 64, f);
			}
			break;
		}
		case 2: {
			CymbalVoice* v = &cymbalVoice;
			v->osc.waveform = s->wave; v->osc.midiFreq = (s->coarse << 8) | s->fine;
			v->modOsc.waveform = s->mod1Wave; v->modOsc2.waveform = s->mod2Wave;
			v->modOsc.midiFreq = (s->mod1Coarse << 8) | 64; v->modOsc2.midiFreq = (s->mod2Coarse << 8) | 64;
			v->fmModAmount1 = s->mod1Gain / 127.f; v->fmModAmount2 = s->mod2Gain / 127.f;
			slopeEg2_setAttack(&v->oscVolEg, s->attack, 0); slopeEg2_setDecay(&v->oscVolEg, s->decay, 0);
			slopeEg2_setSlope(&v->oscVolEg, s->slope); v->oscVolEg.repeat = s->repeat;
			v->volumeMod = s->veloMod; v->vol = s->vol / 127.f;
			setFilter(&v->filter, &v->filterType, s);
			setDistortionShape(&v->distortion, s->drive / 127.f);
			setTrans(&v->transGen, s); v->pwm = s->pwm / 127.f;
			v->FaderVolumeFilter.b = 1;
			Cymbal_trigger(s->velo, 60); lfoTrigger(s);
			for (int b = 0; b < s->numBlocks; b++) {
				lfoBlock(s, &v->filter, &v->osc, &v->vol, &v->distortion); SVF_recalcFreq(&v->filter); Cymbal_calcAsync(); Cymbal_calcSyncBlock(buf, 64); decimate(s, buf);
				fwrite(buf, 2, 64, f);
			}
			break;
		}
		case 3: {
			HiHatVoice* v = &hatVoice;
			v->osc.waveform = s->wave; v->osc.midiFreq = (s->coarse << 8) | s->fine;
			v->modOsc.waveform = s->mod1Wave; v->modOsc2.waveform = s->mod2Wave;
			v->modOsc.midiFreq = (s->mod1Coarse << 8) | 64; v->modOsc2.midiFreq = (s->mod2Coarse << 8) | 64;
			v->fmModAmount1 = s->mod1Gain / 127.f; v->fmModAmount2 = s->mod2Gain / 127.f;
			slopeEg2_setAttack(&v->oscVolEg, s->attack, 0);
			v->decayClosed = slopeEg2_calcDecay(s->decay); v->decayOpen = slopeEg2_calcDecay(s->decay);
			slopeEg2_setSlope(&v->oscVolEg, s->slope);
			v->volumeMod = s->veloMod; v->vol = s->vol / 127.f;
			setFilter(&v->filter, &v->filterType, s);
			setDistortionShape(&v->distortion, s->drive / 127.f);
			setTrans(&v->transGen, s); v->pwm = s->pwm / 127.f;
			v->FaderVolumeFilter.b = 1;
			HiHat_trigger(s->velo, s->hatOpen, 60); lfoTrigger(s);
			for (int b = 0; b < s->numBlocks; b++) {
				lfoBlock(s, &v->filter, &v->osc, &v->vol, &v->distortion); SVF_recalcFreq(&v->filter); HiHat_calcAsync(); HiHat_calcSyncBlock(buf, 64); decimate(s, buf);
				fwrite(buf, 2, 64, f);
			}
			break;
		}
		}
		fclose(f);
		printf("ref %s\n", s->name);
	}
	return 0;
}
