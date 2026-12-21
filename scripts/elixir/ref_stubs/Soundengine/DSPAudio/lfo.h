#ifndef LFO_H_
#define LFO_H_
typedef struct { int dummy; } Lfo;
static inline void lfo_init(Lfo* l){ (void)l; }
static inline void lfo_retrigger(int v){ (void)v; }
#endif
