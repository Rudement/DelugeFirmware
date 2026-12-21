/* kitref: the LXR's Lfo and ModulationNode structs as the parser writes them (lfo.h,
 * modulationNode.h), without running any modulation: the kit check compares unmodulated voices. */
#ifndef LFO_H_
#define LFO_H_
#include <stdint.h>
#include "Soundengine/DSPAudio/modulationNode.h"
enum { LFO_SINE, LFO_TRI, LFO_SAW_UP, LFO_SAW_DOWN, LFO_REC, LFO_NOISE, LFO_EXP_UP, LFO_EXP_DOWN, NUM_LFO_WAVEFORMS };
typedef struct LfoStruct {
	uint32_t phase, phaseInc; uint8_t waveform, retrigger; uint32_t phaseOffset; float rnd; uint8_t sync; float freq;
	ModulationNode modTarget; float modNodeValue;
} Lfo;
static inline void lfo_init(Lfo* l) { (void)l; }
static inline void lfo_retrigger(uint8_t v) { (void)v; }
static inline void lfo_setFreq(Lfo* l, float f) { l->freq = f; }
static inline void lfo_setSync(Lfo* l, uint8_t s) { l->sync = s; }
#endif
