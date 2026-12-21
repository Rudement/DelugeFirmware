/* Shared test scenarios for the LXR reference build and the Elixir port. All values are LXR
 * parameter values (0..127), exactly as the LXR's MIDI parser receives them. */
#pragma once
#include <stdint.h>

typedef struct {
	const char* name;
	int model;      /* 0 drum, 1 snare, 2 cymbal, 3 hat */
	int coarse;     /* main osc coarse note */
	int wave;
	int pwm;
	int attack, decay, slope, repeat;
	int pitchDecay, pitchSlope, pitchMod; /* drum/snare */
	int modWave, modCoarse, fmAmount, mixMode; /* drum */
	int noiseFreq, mix;                        /* snare */
	int mod1Wave, mod1Coarse, mod1Gain, mod2Wave, mod2Coarse, mod2Gain; /* metal */
	int transType, transLevel, transPitch;
	int filterType, cutoff, reso, filterDrive;
	int drive;
	int hatOpen;
	int retriggerBlock; /* 0 = none; else retrigger after this many blocks */
	int numBlocks;
	/* Added with the kit features. 0 = the LXR/Elixir default (fine 63, vol 127, velo 100, decim 127). */
	int fine, vol, velo, veloMod, decim, decimAll;
	/* One LFO on this voice: lfoTgt 0 none, 1 filter cutoff, 2 main osc coarse, 3 volume, 4 drive */
	int lfoTgt, lfoWave, lfoFreq, lfoAmt, lfoOff, lfoRetrig, lfoSync, bpm;
} Scenario;

static const Scenario kScenarios[] = {
    /*name           mdl crs wav pwm  atk dec slp rep  pdc psl pmd  mwv mcr fma mix  nf  mx  m1w m1c m1g m2w m2c m2g  ttp tlv tpt  ft  cut rso fdr  drv  open retrig blocks*/
    {"kick_init",     0,  31, 0,  0,   0, 21, 46, 0,   26, 22, 44,  0,  0,  0, 0,   0,  0,  0,  0,  0,  0,  0,  0,   0,  0,  0,   0, 127, 0,  0,   63,  0, 0, 700},
    {"kick_fm_click", 0,  33, 0,  0,   0, 40, 60, 0,   35, 40, 70,  0, 45, 90, 0,   0,  0,  0,  0,  0,  0,  0,  0,   2, 100, 60, 0, 110, 40, 30,  80,  0, 0, 700},
    {"tom_mix_saw",   0,  45, 2,  0,  20, 50, 30, 0,   60, 64, 20,  3, 57, 70, 1,   0,  0,  0,  0,  0,  0,  0,  0,   1, 50,  0,   1,  90, 60, 10,  40,  0, 0, 700},
    {"kick_pwm_lp2",  0,  36, 5, 40,   0, 30, 50, 0,   30, 30, 50,  5, 48, 60, 0,   0,  0,  0,  0,  0,  0,  0,  0,   0, 90, 70,   6,  70, 80, 50,  63,  0, 0, 700},
    {"kick_retrig",   0,  31, 0,  0,  10, 35, 46, 0,   26, 22, 44,  0,  0,  0, 0,   0,  0,  0,  0,  0,  0,  0,  0,   5, 80, 40,   2, 100, 40,  0,  63,  0, 60, 700},
    {"snare_init",    1,  45, 1,  0,   0, 10, 10, 0,   14, 15, 81,  0,  0,  0, 0, 127, 61,  0,  0,  0,  0,  0,  0,   0, 90, 64,   0, 127, 0,  0,   63,  0, 0, 500},
    {"snare_rep_hp",  1,  50, 3,  0,   5, 25, 40, 3,   20, 64, 60,  0,  0,  0, 0,  90, 80,  0,  0,  0,  0,  0,  0,   9, 100, 50,  1,  60, 30, 20, 100,  0, 0, 500},
    {"cymbal_init",   2, 127, 4,  0,   0,107,  0, 0,    0,  0,  0,  0,  0,  0, 0,   0,  0,  0,  0,  0,  0,  0,  0,   0,  0,  0,   1,  68, 0,  0,   63,  0, 0, 900},
    {"cymbal_fm_rep", 2,  70, 0,  0,  10, 90, 30, 4,    0,  0,  0,  0,  0,  0, 0,   0,  0,  2, 83, 90,  4, 100, 70,  7, 80, 80,   4,  90, 50, 30,  63,  0, 0, 900},
    {"hat_closed",    3,  50, 0,  0,   0,  5,  6, 0,    0,  0,  0,  0,  0,  0, 0,   0,  0,  0, 56,127,  0,127,127,   0,  0,  0,   1, 104, 0,  0,   63,  0, 0, 300},
    {"hat_open",      3,  50, 0,  0,   0, 17,  6, 0,    0,  0,  0,  0,  0,  0, 0,   0,  0,  0, 56,127,  0,127,127,   8, 70, 64,   1, 104, 0,  0,   63,  1, 0, 400},
    /*                                                                                                                                                       fine vol velo vm dec dall  lt lw lf la lo lr ls bpm */
    {"kick_vol_velo", 0,  33, 0,  0,   0, 40, 60, 0,   35, 40, 70,  0, 45, 90, 0,   0,  0,  0,  0,  0,  0,  0,  0,   2, 100, 60, 0, 110, 40, 30,  80,  0, 0, 700,  90, 80, 70, 1,  0,  0,   0},
    {"kick_lfo_cut",  0,  31, 0,  0,   0, 60, 46, 0,   26, 22, 44,  0,  0,  0, 0,   0,  0,  0,  0,  0,  0,  0,  0,   0,  0,  0,   0,  80, 70,  0,  63,  0, 0, 700,   0,  0,  0, 0,  0,  0,   1, 0, 90, 60, 0, 0, 0, 0},
    {"kick_lfo_pitch",0,  36, 2,  0,   0, 60, 46, 0,   26, 22, 20,  0,  0,  0, 0,   0,  0,  0,  0,  0,  0,  0,  0,   0,  0,  0,   0, 127, 0,  0,  63,  0, 0, 700,   0,  0,  0, 0,  0,  0,   2, 1, 70, 30, 40, 1, 0, 0},
    {"kick_lfo_sync", 0,  31, 0,  0,   0, 70, 46, 0,   26, 22, 44,  0,  0,  0, 0,   0,  0,  0,  0,  0,  0,  0,  0,   0,  0,  0,   0, 100, 60,  0, 63,  0, 0, 700,   0,  0,  0, 0,  0,  0,   1, 4, 0, 80, 20, 1, 10, 133},
    {"kick_crush",    0,  31, 3,  0,   0, 40, 46, 0,   26, 22, 44,  0,  0,  0, 0,   0,  0,  0,  0,  0,  0,  0,  0,   0,  0,  0,   0, 127, 0,  0,  63,  0, 0, 700,  20,  0,  0, 0, 40, 100,  0},
    {"snare_vel_crush",1, 45, 1,  0,   0, 20, 10, 0,   14, 15, 81,  0,  0,  0, 0, 127, 61,  0,  0,  0,  0,  0,  0,   0, 90, 64,   0, 127, 0,  0,   63,  0, 0, 500, 100, 90, 50, 1, 60,  0,   0},
    {"snare_lfo_vol", 1,  45, 1,  0,   0, 40, 10, 0,   14, 15, 81,  0,  0,  0, 0, 127, 61,  0,  0,  0,  0,  0,  0,   0, 90, 64,   0, 127, 0,  0,   63,  0, 0, 500,   0,  0,  0, 0,  0,  0,   3, 0, 100, 100, 0, 1, 0, 0},
    {"cym_vel_lfo_drv",2, 70, 0,  0,  10, 90, 30, 4,    0,  0,  0,  0,  0,  0, 0,   0,  0,  2, 83, 90,  4, 100, 70,  7, 80, 80,   4,  90, 50, 30,  63,  0, 0, 900,  30, 100, 90, 1,  0,  0,   4, 6, 90, 70, 0, 1, 0, 0},
    {"hat_vel_crush", 3,  50, 0,  0,   0, 17,  6, 0,    0,  0,  0,  0,  0,  0, 0,   0,  0,  0, 56,127,  0,127,127,   8, 70, 64,   1, 104, 0,  0,   63,  1, 0, 400, 127, 110, 40, 1, 90, 70,   0},
};
static const int kNumScenarios = sizeof(kScenarios) / sizeof(kScenarios[0]);

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
/* Debug overrides: OVR="field=value,field=value" applied to every scenario. */
static const struct { const char* n; size_t o; } kFields[] = {
#define F(x) {#x, offsetof(Scenario, x)}
    F(model), F(coarse), F(wave), F(pwm), F(attack), F(decay), F(slope), F(repeat), F(pitchDecay), F(pitchSlope),
    F(pitchMod), F(modWave), F(modCoarse), F(fmAmount), F(mixMode), F(noiseFreq), F(mix), F(mod1Wave), F(mod1Coarse),
    F(mod1Gain), F(mod2Wave), F(mod2Coarse), F(mod2Gain), F(transType), F(transLevel), F(transPitch), F(filterType),
    F(cutoff), F(reso), F(filterDrive), F(drive), F(hatOpen), F(retriggerBlock), F(numBlocks),
    F(fine), F(vol), F(velo), F(veloMod), F(decim), F(decimAll), F(lfoTgt), F(lfoWave), F(lfoFreq), F(lfoAmt), F(lfoOff),
    F(lfoRetrig), F(lfoSync), F(bpm)
#undef F
};
static inline void applyDefaults(Scenario* s) {
	if (!s->fine) s->fine = 63;
	if (!s->vol) s->vol = 127;
	if (!s->velo) s->velo = 100;
	if (!s->decim) s->decim = 127;
	if (!s->decimAll) s->decimAll = 127;
	if (!s->bpm) s->bpm = 120;
}
static inline void applyOverrides(Scenario* s) {
	const char* e = getenv("OVR");
	applyDefaults(s);
	if (!e) return;
	char buf[512]; strncpy(buf, e, sizeof buf - 1); buf[sizeof buf - 1] = 0;
	for (char* t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
		char* eq = strchr(t, '='); if (!eq) continue; *eq = 0;
		for (size_t i = 0; i < sizeof kFields / sizeof kFields[0]; i++)
			if (!strcmp(kFields[i].n, t)) *(int*)((char*)s + kFields[i].o) = atoi(eq + 1);
	}
}
