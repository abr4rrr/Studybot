#pragma once

#include <stdint.h>

namespace StudyBotInput {

enum class Gesture { None, Tap, Apps, Controls, DismissControls, Cancel };

struct Event {
  Gesture gesture;
  int16_t x, y;
  Event(Gesture kind = Gesture::None, int16_t screenX = 0, int16_t screenY = 0)
      : gesture(kind), x(screenX), y(screenY) {}
};

inline int distance(int value) { return value < 0 ? -value : value; }

inline void toScreen(int16_t rawX, int16_t rawY, uint8_t rotation, int16_t &x, int16_t &y) {
  rawX = rawX < 0 ? 0 : rawX > 465 ? 465 : rawX;
  rawY = rawY < 0 ? 0 : rawY > 465 ? 465 : rawY;
  switch (rotation & 3) {
  case 1:
    x = rawY;
    y = 465 - rawX;
    break;
  case 2:
    x = 465 - rawX;
    y = 465 - rawY;
    break;
  case 3:
    x = 465 - rawY;
    y = rawX;
    break;
  default:
    x = rawX;
    y = rawY;
  }
}

inline Gesture classify(int startX, int startY, int x, int y, int movement, uint32_t duration) {
  int dx = x - startX, dy = y - startY;
  if (distance(dx) >= 55 && distance(dx) * 10 > distance(dy) * 13)
    return Gesture::Apps;
  if (distance(dy) >= 55 && distance(dy) * 10 > distance(dx) * 13) {
    if (dy > 0 && startY <= 155)
      return Gesture::Controls;
    if (dy < 0)
      return Gesture::DismissControls;
  }
  if (movement < 30 && duration <= 500)
    return Gesture::Tap;
  return Gesture::Cancel;
}

class TouchTracker {
public:
  Event sample(bool present, int16_t x, int16_t y, uint32_t now) {
    if (present) {
      if (!active_) {
        active_ = true;
        startX_ = x;
        startY_ = y;
        downAt_ = now;
        movement_ = 0;
      }
      x_ = x;
      y_ = y;
      lastSeen_ = now;
      int moveX = distance(x - startX_), moveY = distance(y - startY_);
      if (moveX > movement_)
        movement_ = moveX;
      if (moveY > movement_)
        movement_ = moveY;
      return {};
    }
    if (!active_ || uint32_t(now - lastSeen_) < 60)
      return {};
    active_ = false;
    return {classify(startX_, startY_, x_, y_, movement_, lastSeen_ - downAt_), x_, y_};
  }

  bool active() const { return active_; }

private:
  bool active_ = false;
  int16_t startX_ = 0, startY_ = 0, x_ = 0, y_ = 0;
  int movement_ = 0;
  uint32_t downAt_ = 0, lastSeen_ = 0;
};

class DoubleTap {
public:
  bool tap(int16_t x, int16_t y, uint32_t now) {
    if (waiting_ && uint32_t(now - lastTap_) <= 400 && distance(x - x_) < 45 &&
        distance(y - y_) < 45) {
      clear();
      return true;
    }
    waiting_ = true;
    lastTap_ = now;
    x_ = x;
    y_ = y;
    return false;
  }

  void clear() { waiting_ = false; }

private:
  bool waiting_ = false;
  uint32_t lastTap_ = 0;
  int16_t x_ = 0, y_ = 0;
};

}
