#ifndef VELOCITYMODULATION_H_
#define VELOCITYMODULATION_H_
typedef struct { float amount; } ModulationNode;
extern ModulationNode velocityModulators[6];
static inline void modNode_updateValue(ModulationNode* n, float v){ (void)n; (void)v; }
#endif
