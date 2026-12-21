/* test stub: CMSIS __PKHBT, which the LXR FX code uses and the voice stubs did not need */
#pragma once
#include <stdint.h>
#define __PKHBT(ARG1, ARG2, ARG3) ((((int32_t)(ARG1)) & 0x0000FFFFUL) | ((((int32_t)(ARG2)) << (ARG3)) & 0xFFFF0000UL))
