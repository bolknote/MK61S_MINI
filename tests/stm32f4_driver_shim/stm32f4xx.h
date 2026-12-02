#pragma once
#include "Arduino.h"

struct DWT_Type { uint32_t CYCCNT; };
inline DWT_Type model_dwt{};
#define DWT (&model_dwt)
