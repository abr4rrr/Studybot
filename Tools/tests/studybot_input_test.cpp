#include "../../studybot_code/StudyBotInput.h"
#include <assert.h>
#include <stdio.h>

using namespace StudyBotInput;

Event release(TouchTracker &touch, uint32_t lastSeen) {
  assert(touch.sample(false, 0, 0, lastSeen + 20).gesture == Gesture::None);
  assert(touch.sample(false, 0, 0, lastSeen + 40).gesture == Gesture::None);
  return touch.sample(false, 0, 0, lastSeen + 60);
}

int main() {
  TouchTracker right;
  right.sample(true, 95, 230, 100);
  right.sample(true, 120, 230, 120);
  assert(right.sample(false, 0, 0, 140).gesture == Gesture::None);
  assert(right.active());
  right.sample(true, 180, 232, 160);
  right.sample(true, 210, 234, 180);
  assert(release(right, 180).gesture == Gesture::Apps);
  assert(!right.active());
  assert(right.sample(false, 0, 0, 260).gesture == Gesture::None);

  TouchTracker left;
  left.sample(true, 365, 230, 100);
  left.sample(true, 250, 232, 160);
  assert(release(left, 160).gesture == Gesture::Apps);

  TouchTracker top;
  top.sample(true, 233, 35, 100);
  top.sample(true, 237, 145, 220);
  assert(release(top, 220).gesture == Gesture::Controls);
  assert(classify(233, 240, 233, 345, 105, 120) == Gesture::Cancel);
  assert(classify(233, 340, 233, 200, 140, 120) == Gesture::DismissControls);
  assert(classify(100, 100, 180, 180, 80, 120) == Gesture::Cancel);

  TouchTracker tap;
  tap.sample(true, 233, 88, 100);
  tap.sample(true, 235, 90, 140);
  Event shortTap = release(tap, 140);
  assert(shortTap.gesture == Gesture::Tap && shortTap.x == 235 && shortTap.y == 90);
  TouchTracker hold;
  hold.sample(true, 230, 230, 100);
  hold.sample(true, 230, 230, 5100);
  assert(release(hold, 5100).gesture == Gesture::Cancel);
  TouchTracker returnDrag;
  returnDrag.sample(true, 230, 230, 100);
  returnDrag.sample(true, 310, 230, 150);
  returnDrag.sample(true, 230, 230, 200);
  assert(release(returnDrag, 200).gesture == Gesture::Cancel);

  TouchTracker wrapping;
  wrapping.sample(true, 233, 230, UINT32_MAX - 30);
  assert(wrapping.sample(false, 0, 0, 10).gesture == Gesture::None);
  assert(wrapping.sample(false, 0, 0, 35).gesture == Gesture::Tap);

  DoubleTap doubleTap;
  assert(!doubleTap.tap(230, 220, 100));
  assert(doubleTap.tap(235, 225, 420));
  assert(!doubleTap.tap(230, 220, 600));
  assert(!doubleTap.tap(230, 220, 1100));
  doubleTap.clear();
  assert(!doubleTap.tap(230, 220, 1200));
  assert(!doubleTap.tap(100, 220, 1300));
  doubleTap.clear();
  assert(!doubleTap.tap(230, 220, UINT32_MAX - 100));
  assert(doubleTap.tap(230, 220, 150));

  const int points[][2] = {{0, 0}, {465, 0}, {0, 465}, {465, 465}, {155, 233}};
  for (int rotation = 0; rotation < 4; ++rotation) {
    for (const auto &p : points) {
      int rawX = p[0], rawY = p[1];
      if (rotation == 1) {
        rawX = 465 - p[1];
        rawY = p[0];
      }
      if (rotation == 2) {
        rawX = 465 - p[0];
        rawY = 465 - p[1];
      }
      if (rotation == 3) {
        rawX = p[1];
        rawY = 465 - p[0];
      }
      int16_t x, y;
      toScreen(rawX, rawY, rotation, x, y);
      assert(x == p[0] && y == p[1]);
    }
  }
  int16_t x, y;
  toScreen(-1, 466, 1, x, y);
  assert(x == 465 && y == 465);
  puts("StudyBot gesture, touch-gap, double-tap and orientation checks passed.");
}
