#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mk61ai {
inline bool quantize_ffn_trits(const float *input, float &scale, std::int8_t *codes,
                               std::int32_t &sum) {
  float maximum = 0.0f;
  for (unsigned j = 0; j < 32; ++j) {
    if (!std::isfinite(input[j])) return false;
    maximum = std::max(maximum, std::fabs(input[j]));
  }
  scale = maximum * 0.5f;
  const float threshold = scale * 0.5f;
  sum = 0;
  for (unsigned j = 0; j < 32; ++j) {
    const float x = input[j];
    codes[j] = x != 0.0f && std::fabs(x) >= threshold ? (x < 0.0f ? -1 : 1) : 0;
    sum += codes[j];
  }
  return true;
}
}
