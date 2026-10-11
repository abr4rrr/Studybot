#include "../../studybot_code/StudyBotFace.h"
#include <assert.h>
#include <stdio.h>

int main() {
  using namespace StudyBotFace;
  assert(blinkClosure(0) == 0 && blinkClosure(BlinkDurationMs) == 0);
  assert(blinkClosure(80) == 1 && blinkClosure(109) == 1);
  float last = 0;
  for (unsigned t = 0; t <= 80; t++) {
    float value = blinkClosure(t);
    assert(value >= last && value >= 0 && value <= 1);
    last = value;
  }
  last = 1;
  for (unsigned t = 110; t <= BlinkDurationMs; t++) {
    float value = blinkClosure(t);
    assert(value <= last && value >= 0 && value <= 1);
    last = value;
  }
  assert(circleCoverage(0, 78) == 255);
  assert(circleCoverage(80 * 80, 78) == 0);
  assert(circleCoverage(78 * 78, 78) > 0 && circleCoverage(78 * 78, 78) < 255);
  const float openings[] = {0.0f, 8.0f, 19.4f, 24.0f, 60.0f, 120.0f};
  for (float openness : openings) {
    for (int x = -79; x <= 79; x++) {
      const float dx = x + 0.5f;
      const EyeColumn column = eyeColumn(dx, 225, 78, openness);
      for (int y = 146; y <= 304; y++) {
        const float dy = y + 0.5f - 225, lidY = dy + openness;
        const unsigned alpha = (unsigned)circleCoverage(dx * dx + dy * dy, 78) *
                               (255 - circleCoverage(dx * dx + lidY * lidY, 78)) / 255;
        const bool upperEdge = y >= column.first && y <= column.last && y < column.interiorFirst;
        const bool visible = y >= column.visibleFirst && y <= column.last;
        const bool solid = column.solidFirst <= column.solidLast &&
                           y >= column.solidFirst && y <= column.solidLast;
        assert(!solid || alpha == 255);
        assert(!alpha || upperEdge || visible);
        assert(!(upperEdge && visible));
        if (alpha) {
          const FrameRect bounds = logicalRect(Frame::Blink);
          assert(y >= bounds.y && y < bounds.y + bounds.height);
          assert(133 + x >= bounds.x && 333 + x < bounds.x + bounds.width);
        }
      }
    }
  }
  struct Shape { float rx, ry, edgeRadius, straightX, straightY; };
  const Shape shapes[] = {{78, 78, 78, 0, 0}, {78, 11.7f, 11.7f, 0, 0},
                          {73, 6.7f, 6.7f, 0, 0}, {13, 13, 13, 53.3f, 0},
                          {1.95f, 1.95f, 1.95f, 64.35f, 0},
                          {23.4f, 23.4f, 23.4f, 0, 54.6f}};
  for (const Shape &shape : shapes) {
    for (int x = -81; x <= 81; x++) {
      const float dx = fmaxf(0, fabsf(x + 0.5f) - shape.straightX) / shape.rx;
      const SoftColumn column = softColumn(225, dx, shape.ry, shape.edgeRadius, shape.straightY);
      for (int y = 143; y <= 307; y++) {
        const float dy = fmaxf(0, fabsf(y + 0.5f - 225) - shape.straightY) / shape.ry;
        const unsigned alpha = circleCoverage((dx * dx + dy * dy) *
                                               shape.edgeRadius * shape.edgeRadius, shape.edgeRadius);
        const bool solid = column.solidFirst <= column.solidLast &&
                           y >= column.solidFirst && y <= column.solidLast;
        assert(!solid || alpha == 255);
        assert(!alpha || (y >= column.first && y <= column.last));
      }
    }
  }
  const Frame kinds[] = {Frame::Blink, Frame::Reaction};
  for (Frame kind : kinds) {
   for (int rotation = 0; rotation < 4; rotation++) {
    const FrameRect logical = logicalRect(kind);
    const FrameRect rect = frameRect(466, 466, rotation, kind);
    assert(rect.x >= 0 && rect.y >= 0);
    assert(rect.x + rect.width <= 466 && rect.y + rect.height <= 466);
    assert(rect.width * rect.height == logical.width * logical.height);
    assert(rect.x % 2 == 0 && rect.y % 2 == 0);
    assert(rect.width % 2 == 0 && rect.height % 2 == 0);
    for (int y = logical.y; y < logical.y + logical.height; y++) {
      for (int x = logical.x; x < logical.x + logical.width; x++) {
        const int index = frameIndex(x, y, 466, 466, rotation);
        const int nativeX = index % 466, nativeY = index / 466;
        assert(nativeX >= rect.x && nativeX < rect.x + rect.width);
        assert(nativeY >= rect.y && nativeY < rect.y + rect.height);
      }
    }
    // Animation transfers leave the top recording and battery indicators alone.
    const int dot = frameIndex(233, 88, 466, 466, rotation);
    assert(dot % 466 < rect.x || dot % 466 >= rect.x + rect.width ||
           dot / 466 < rect.y || dot / 466 >= rect.y + rect.height);
   }
  }
  puts("Blink easing, antialiased edges and face transfer bounds in all orientations passed.");
}
