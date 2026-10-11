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
  puts("Blink timing, smooth opening and closing, and partial edge coverage passed.");
}
