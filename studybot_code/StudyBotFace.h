#pragma once

#include <math.h>
#include <stdint.h>

namespace StudyBotFace {
constexpr uint32_t BlinkDurationMs = 280;
constexpr uint32_t FrameIntervalMs = 16;
constexpr int Left = 30, Top = 104, Width = 406, Height = 210;

struct FrameRect { int x, y, width, height; };
enum class Frame { Full, Blink, Reaction };

inline FrameRect logicalRect(Frame frame) {
  return frame == Frame::Blink ? FrameRect{54, 146, 358, 160}
                              : FrameRect{Left, Top, Width, Height};
}

inline int frameIndex(int x, int y, int width, int height, int rotation) {
  switch (rotation) {
  case 1: return x * height + height - 1 - y;
  case 2: return (height - 1 - y) * width + width - 1 - x;
  case 3: return (width - 1 - x) * height + y;
  default: return y * width + x;
  }
}

inline FrameRect frameRect(int width, int height, int rotation, Frame frame) {
  const FrameRect rect = logicalRect(frame);
  switch (rotation) {
  case 1: return {height - rect.y - rect.height, rect.x, rect.height, rect.width};
  case 2: return {width - rect.x - rect.width, height - rect.y - rect.height, rect.width, rect.height};
  case 3: return {rect.y, width - rect.x - rect.width, rect.height, rect.width};
  default: return rect;
  }
}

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

struct EyeColumn {
  int first, last, interiorFirst, visibleFirst, solidFirst, solidLast;
};

inline EyeColumn eyeColumn(float dx, float cy, float radius, float openness) {
  const float squared = dx * dx;
  const float outerSquared = (radius + 0.5f) * (radius + 0.5f);
  if (squared >= outerSquared)
    return {1, 0, 1, 1, 1, 0};
  const float outer = sqrtf(outerSquared - squared);
  const int first = (int)ceilf(cy - outer - 0.5f);
  const int last = (int)floorf(cy + outer - 0.5f);
  const float innerSquared = (radius - 0.5f) * (radius - 0.5f);
  if (squared > innerSquared)
    return {first, last, last + 1, last + 1, last + 1, last};
  const float inner = sqrtf(innerSquared - squared);
  const int interiorFirst = (int)ceilf(cy - inner - 0.5f);
  return {first, last, interiorFirst,
          (int)fmaxf(interiorFirst, floorf(cy - openness + inner - 0.5f)),
          (int)fmaxf(interiorFirst, ceilf(cy - openness + outer - 0.5f)),
          (int)floorf(cy + inner - 0.5f)};
}

struct SoftColumn { int first, last, solidFirst, solidLast; };

inline SoftColumn softColumn(float cy, float normalizedX, float ry,
                             float edgeRadius, float straightY = 0) {
  const float squared = normalizedX * normalizedX;
  const float outerRadius = 1 + 0.5f / edgeRadius;
  if (squared >= outerRadius * outerRadius)
    return {1, 0, 1, 0};
  const float outer = straightY + ry * sqrtf(outerRadius * outerRadius - squared);
  const int first = (int)ceilf(cy - outer - 0.5f);
  const int last = (int)floorf(cy + outer - 0.5f);
  const float innerRadius = 1 - 0.5f / edgeRadius;
  if (squared > innerRadius * innerRadius)
    return {first, last, last + 1, last};
  const float inner = straightY + ry * sqrtf(innerRadius * innerRadius - squared);
  return {first, last, (int)ceilf(cy - inner - 0.5f),
          (int)floorf(cy + inner - 0.5f)};
}
} // namespace StudyBotFace
