/* Test scenarios for the LXR FX bus port: shared by ref_fx.c (Erica's original FX code) and
 * port_fx.cpp (the Deluge port). Values are the LXR kit's PAR_FX_* bytes. A second P1 value
 * (p1b >= 0) arrives at frame `changeAt`, to exercise the delay's time crossfade. */
#pragma once
typedef struct {
	const char* name;
	int type, amount, p1, p2, p3, p4, distType, ratio, wave, delayType;
	int changeAt, p1b;
} FxScenario;

static const FxScenario kFxScenarios[] = {
    /* name            type amt  p1   p2   p3   p4  dist ratio wave dly  changeAt p1b */
    {"off",             0,  50,  0,   0,   0,   0,   0,   0,   3,   0,   0,     -1},
    {"tube",            1,  70,  64,  40,  90,  100, 0,   0,   3,   0,   0,     -1},
    {"tube_hot",        1,  100, 127, 127, 30,  127, 0,   0,   3,   0,   0,     -1},
    {"fold",            1,  100, 30,  20,  60,  110, 1,   0,   3,   0,   0,     -1},
    {"rat",             1,  80,  50,  60,  70,  120, 2,   0,   3,   0,   0,     -1},
    {"rat_feedback",    1,  100, 100, 127, 40,  90,  2,   0,   3,   0,   0,     -1},
    {"ring_square",     2,  100, 100, 0,   0,   0,   0,   0,   3,   0,   0,     -1},
    {"ring_sine",       2,  60,  40,  0,   0,   0,   0,   0,   0,   0,   0,     -1},
    {"ring_saw",        2,  80,  10,  0,   0,   0,   0,   0,   2,   0,   0,     -1},
    {"comp",            3,  100, 10,  50,  60,  40,  0,   2,   3,   0,   0,     -1},
    {"comp_hard",       3,  70,  0,   0,   100, 127, 0,   5,   3,   0,   0,     -1},
    {"delay",           4,  50,  64,  30,  100, 70,  0,   0,   3,   0,   0,     -1},
    {"delay_change",    4,  60,  64,  30,  100, 70,  0,   0,   3,   0,   44140, 20},
    {"delay_long",      4,  70,  127, 127, 127, 110, 0,   0,   3,   0,   0,     -1},
    {"delay_dark",      4,  100, 90,  80,  20,  120, 0,   0,   3,   0,   0,     -1},
    {"pingpong",        4,  60,  50,  50,  90,  80,  0,   0,   3,   1,   0,     -1},
    {"pingpong_change", 4,  60,  50,  50,  90,  80,  0,   0,   3,   1,   30000, 100},
};
static const int kNumFxScenarios = sizeof(kFxScenarios) / sizeof(kFxScenarios[0]);

#define FX_FRAMES (4138 * 32) /* about 3 s, whole blocks */
#define FX_BLOCK 32

/* The test input: kick-like low sine bursts (both sides), noise bursts (snare-like, different on
 * each side) and a quiet tone, so every effect has transients, tails and silence to chew on. */
#include <math.h>
static inline void fxTestInput(short* buf, int frames) {
	unsigned rng = 12345u;
	for (int i = 0; i < frames; i++) {
		const int t = i % 11035;           /* a hit every quarter second */
		const double env = exp(-t / 2500.0);
		double l = 18000.0 * env * sin(2 * 3.14159265358979 * 55.0 * t / 44140.0);
		double r = l;
		if ((i / 11035) % 2 == 1) {       /* every other hit gets a noise burst */
			rng = rng * 1664525u + 1013904223u;
			const double n1 = ((int)(rng >> 16) - 32768) / 32768.0;
			rng = rng * 1664525u + 1013904223u;
			const double n2 = ((int)(rng >> 16) - 32768) / 32768.0;
			l += 9000.0 * exp(-t / 900.0) * n1;
			r += 9000.0 * exp(-t / 900.0) * n2;
		}
		l += 1500.0 * sin(2 * 3.14159265358979 * 440.0 * i / 44140.0);
		r += 1200.0 * sin(2 * 3.14159265358979 * 660.0 * i / 44140.0);
		if (l > 32767) l = 32767; if (l < -32768) l = -32768;
		if (r > 32767) r = 32767; if (r < -32768) r = -32768;
		buf[2 * i] = (short)l;
		buf[2 * i + 1] = (short)r;
	}
}
