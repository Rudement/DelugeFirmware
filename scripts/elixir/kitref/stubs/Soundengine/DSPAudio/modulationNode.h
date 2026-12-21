#ifndef VELOCITYMODULATION_H_
#define VELOCITYMODULATION_H_
#include <stdint.h>
typedef union { uint32_t itg; float flt; } kitrefPtrValue;
typedef struct ModulatorStruct { uint16_t destination; uint8_t type; kitrefPtrValue originalValue; float amount; float lastVal; } ModulationNode;
extern ModulationNode velocityModulators[6];
static inline void modNode_init(ModulationNode* n) { (void)n; }
static inline void modNode_updateValue(ModulationNode* n, float v) { (void)n; (void)v; }
static inline void modNode_originalValueChanged(uint16_t i) { (void)i; }
#endif
