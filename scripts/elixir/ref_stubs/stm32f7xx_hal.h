// Test stub: just enough of the STM32 HAL / CMSIS for the LXR DSP sources, built for ARM Linux
// so float conversions and saturating ops behave as on the LXR's Cortex-M7.
#pragma once
#include <stdint.h>
#include <math.h>
static inline uint32_t __QADD16(uint32_t a, uint32_t b){ uint32_t r; __asm__("qadd16 %0,%1,%2":"=r"(r):"r"(a),"r"(b)); return r; }
static inline uint32_t __QSUB16(uint32_t a, uint32_t b){ uint32_t r; __asm__("qsub16 %0,%1,%2":"=r"(r):"r"(a),"r"(b)); return r; }
#include <arm_acle.h>
#define __SSAT(x,n) __ssat((x),(n))
#define __CLZ(x) __builtin_clz(x)
typedef union { struct { uint32_t _r:27; uint32_t Q:1; uint32_t V:1; uint32_t C:1; uint32_t Z:1; uint32_t N:1; } b; uint32_t w; } APSR_Type;
static inline uint32_t __get_APSR(void){ return 0; }
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define UNUSED(x) (void)(x)
typedef int RNG_HandleTypeDef;
uint32_t HAL_RNG_GetRandomNumber(RNG_HandleTypeDef*);
