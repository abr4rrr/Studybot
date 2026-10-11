#pragma once

#include <math.h>
#include <stdint.h>

namespace StudyBotFace {
constexpr uint32_t BlinkDurationMs = 280;
constexpr uint32_t FrameIntervalMs = 16;

inline float ease(float value) {
  value = value < 0 ? 0 : value > 1 ? 1 : value;
  return value * value * (3.0f - 2.0f * value);
}

inline float blinkClosure(uint32_t elapsed) {
  if (elapsed < 80)
    return ease(elapsed / 80.0f);
  if (elapsed < 110)
    return 1.0f;
  return 1.0f - ease((elapsed - 110) / 170.0f);
}

inline uint8_t circleCoverage(float distanceSquared, float radius) {
  if (distanceSquared <= (radius - 0.5f) * (radius - 0.5f))
    return 255;
  if (distanceSquared >= (radius + 0.5f) * (radius + 0.5f))
    return 0;
  return (uint8_t)(255.0f * (radius + 0.5f - sqrtf(distanceSquared)));
}
} // namespace StudyBotFace
