// ==================================================================
// EyeScreen -- a canvas port of the four eye modes drawn on the real
// device (see drawEye/drawSleepyEye/drawAngryEye/drawUrgentEye/
// drawSnoreBubble in Studybot code.ino). Same 466x466 frame, same eye
// geometry and colors as the firmware, so this is an honest preview of
// what the physical screen shows -- not a reinterpretation.
//
// Blink *timing* is approximated for a web animation loop rather than
// copied tick-for-tick from the Arduino delay()-based version; the
// shapes and color values are taken directly from the .ino constants.
//
// One instance drives one <canvas>. That same canvas element is reused
// as the source for a three.js CanvasTexture on the 3D model (see the
// module script below) -- one render loop, two consumers, so the 2D
// dashboard preview and the 3D face always show the same frame.
// ==================================================================
class EyeScreen {
  static W = 466;
  static H = 466;
  static EYE_RADIUS = 78;
  static EYE_OFFSET_X = 100;
  static EYE_CENTER_Y = 225;
  static IDLE_OPENNESS = 60;
  static BLINK_OPENNESS = 8;

  static COLORS = {
    bg: "#000000",
    relaxed: "#ffffff",
    sleepy: "rgb(205,205,215)",
    angryFill: "rgb(250,195,35)",
    angryBorder: "rgb(195,120,15)",
    urgent: "rgb(70,180,255)",
    bubbleFill: "rgb(180,220,245)",
    bubbleBorder: "rgb(90,130,160)",
    bubbleHighlight: "rgb(230,245,252)",
  };

  // [minMs, maxMs] gap before the next blink/animation beat, per mode --
  // mirrors the random(2500,6000) idle-blink pacing in the firmware, with
  // urgent tuned noticeably faster and the calm default slower.
  static NEXT_BEAT_RANGE = {
    relaxed: [4000, 8000],
    sleepy: [2500, 6000],
    angry: [3000, 6000],
    urgent: [1400, 2800],
  };

  static BEAT_DURATION = { relaxed: 950, angry: 320, urgent: 380, sleepy: 260 };

  constructor(canvas) {
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d");
    this.mode = "relaxed";
    this.state = "idle"; // "idle" | "beat"
    this.beatStart = 0;
    this.nextBeatAt = performance.now() + this._randRange("relaxed");
  }

  _randRange(mode) {
    const [a, b] = EyeScreen.NEXT_BEAT_RANGE[mode];
    return a + Math.random() * (b - a);
  }

  setMode(mode) {
    if (!["relaxed", "sleepy", "angry", "urgent"].includes(mode)) return;
    if (mode === this.mode) return;
    this.mode = mode;
    this.state = "idle";
    this.nextBeatAt = performance.now() + this._randRange(mode);
    if (studybotMotion.reduced) this.drawStill();
  }

  drawStill() {
    const now = performance.now();
    this.state = "idle";
    this.nextBeatAt = now + this._randRange(this.mode);
    this.tick(now);
  }

  _endBeat(now) {
    this.state = "idle";
    this.nextBeatAt = now + this._randRange(this.mode);
  }

  // ---- shape primitives (direct translations of the .ino drawing calls) ----
  _roundRect(x, y, w, h, r, color) {
    const ctx = this.ctx;
    r = Math.min(r, w / 2, h / 2);
    ctx.beginPath();
    ctx.moveTo(x + r, y);
    ctx.arcTo(x + w, y, x + w, y + h, r);
    ctx.arcTo(x + w, y + h, x, y + h, r);
    ctx.arcTo(x, y + h, x, y, r);
    ctx.arcTo(x, y, x + w, y, r);
    ctx.closePath();
    ctx.fillStyle = color;
    ctx.fill();
  }

  _circle(cx, cy, r, color) {
    const ctx = this.ctx;
    ctx.beginPath();
    ctx.arc(cx, cy, r, 0, Math.PI * 2);
    ctx.fillStyle = color;
    ctx.fill();
  }

  _relaxedEye(cx, cy, openness) {
    this._circle(cx, cy, EyeScreen.EYE_RADIUS, EyeScreen.COLORS.relaxed);
    this._circle(cx, cy - openness, EyeScreen.EYE_RADIUS, EyeScreen.COLORS.bg);
  }

  _sleepyEye(cx, cy, offsetX) {
    const r = EyeScreen.EYE_RADIUS;
    const barW = r * 1.7, barH = 26;
    this._roundRect(cx + offsetX - barW / 2, cy - barH / 2, barW, barH, barH / 2, EyeScreen.COLORS.sleepy);
  }

  _angryEye(cx, cy, offsetX) {
    const ctx = this.ctx;
    const r = EyeScreen.EYE_RADIUS;
    const dcx = cx + offsetX;
    this._circle(dcx, cy, r, EyeScreen.COLORS.angryBorder);
    this._circle(dcx, cy, r - 5, EyeScreen.COLORS.angryFill);
    // mask off the top half -- flat-top "lowered eyelid" look, same trick as the firmware
    ctx.fillStyle = EyeScreen.COLORS.bg;
    ctx.fillRect(dcx - r - 2, cy - r - 2, (r + 2) * 2, r + 2);
  }

  _urgentEye(cx, cy, widthFactor) {
    const h = 2 * EyeScreen.EYE_RADIUS;
    const w = Math.max(6, h * widthFactor);
    const radius = Math.min(w, h) / 2;
    this._roundRect(cx - w / 2, cy - h / 2, w, h, radius, EyeScreen.COLORS.urgent);
  }

  _teardrop(cx, cy, rr, color) {
    if (rr < 2) return;
    const ctx = this.ctx;
    this._circle(cx, cy, rr, color);
    const b1 = (190 * Math.PI) / 180, b2 = (250 * Math.PI) / 180, tip = (220 * Math.PI) / 180;
    ctx.beginPath();
    ctx.moveTo(cx + rr * Math.cos(b1), cy + rr * Math.sin(b1));
    ctx.lineTo(cx + rr * Math.cos(b2), cy + rr * Math.sin(b2));
    ctx.lineTo(cx + rr * 2 * Math.cos(tip), cy + rr * 2 * Math.sin(tip));
    ctx.closePath();
    ctx.fillStyle = color;
    ctx.fill();
  }

  _snoreBubble(cx, cy, growT) {
    if (growT <= 0.03) return;
    const r = 26 * growT;
    if (r < 2) return;
    this._teardrop(cx, cy, r + 2, EyeScreen.COLORS.bubbleBorder);
    this._teardrop(cx, cy, r, EyeScreen.COLORS.bubbleFill);
    if (r > 6) this._circle(cx + r / 3, cy - r / 4, Math.max(2, r / 5), EyeScreen.COLORS.bubbleHighlight);
  }

  // ---- per-mode frame render ----
  // Keep the existing "sleepy" protocol value for 1-2 tasks.
  _renderAwake(now, leftX, rightX) {
    let openness = EyeScreen.IDLE_OPENNESS;
    if (this.state === "beat") {
      const t = Math.min(1, (now - this.beatStart) / EyeScreen.BEAT_DURATION.sleepy);
      const f = t < 0.5 ? 1 - t / 0.5 : (t - 0.5) / 0.5; // 1 -> 0 -> 1 (open -> closed -> open)
      openness = EyeScreen.BLINK_OPENNESS + (EyeScreen.IDLE_OPENNESS - EyeScreen.BLINK_OPENNESS) * f;
      if (t >= 1) this._endBeat(now);
    }
    this._relaxedEye(leftX, EyeScreen.EYE_CENTER_Y, openness);
    this._relaxedEye(rightX, EyeScreen.EYE_CENTER_Y, openness);
  }

  _renderRelaxed(now, leftX, rightX) {
    let offsetX = 0, bubbleT = 0, showBubble = false;
    if (this.state === "beat") {
      const dur = EyeScreen.BEAT_DURATION.relaxed;
      const t = now - this.beatStart;
      const growEnd = dur * 0.47, holdEnd = dur * 0.63;
      if (t < growEnd) { showBubble = true; bubbleT = t / growEnd; }
      else if (t < holdEnd) { showBubble = true; bubbleT = 1; }
      else if (t < dur) {
        const st = (t - holdEnd) / (dur - holdEnd);
        offsetX = Math.sin(st * Math.PI * 3) * 10 * (1 - st); // damped left-right shimmy, waking up
      } else {
        this._endBeat(now);
      }
    }
    this._sleepyEye(leftX, EyeScreen.EYE_CENTER_Y, offsetX);
    this._sleepyEye(rightX, EyeScreen.EYE_CENTER_Y, offsetX);
    if (showBubble) this._snoreBubble(EyeScreen.W / 2 + 40, EyeScreen.EYE_CENTER_Y + 90, bubbleT);
  }

  _renderAngry(now, leftX, rightX) {
    let offsetX = 0;
    if (this.state === "beat") {
      const t = (now - this.beatStart) / EyeScreen.BEAT_DURATION.angry;
      if (t >= 1) this._endBeat(now);
      else offsetX = Math.sin(t * Math.PI * 4) * 10 * (1 - t); // shimmy, damping back to center
    }
    this._angryEye(leftX, EyeScreen.EYE_CENTER_Y, offsetX);
    this._angryEye(rightX, EyeScreen.EYE_CENTER_Y, offsetX);
  }

  _renderUrgent(now, leftX, rightX) {
    let widthFactor = 1;
    if (this.state === "beat") {
      const t = (now - this.beatStart) / EyeScreen.BEAT_DURATION.urgent;
      if (t >= 1) this._endBeat(now);
      else {
        const f = t < 0.5 ? 1 - t / 0.5 : (t - 0.5) / 0.5; // 1 -> 0 -> 1
        widthFactor = 1 - 0.7 * (1 - f); // squeeze down to 0.3 and back, same as playUrgentBlink()
      }
    }
    this._urgentEye(leftX, EyeScreen.EYE_CENTER_Y, widthFactor);
    this._urgentEye(rightX, EyeScreen.EYE_CENTER_Y, widthFactor);
  }

  tick(now) {
    if (this.state === "idle" && now >= this.nextBeatAt) {
      this.state = "beat";
      this.beatStart = now;
    }
    const ctx = this.ctx;
    ctx.fillStyle = EyeScreen.COLORS.bg;
    ctx.fillRect(0, 0, EyeScreen.W, EyeScreen.H);
    const leftX = EyeScreen.W / 2 - EyeScreen.EYE_OFFSET_X;
    const rightX = EyeScreen.W / 2 + EyeScreen.EYE_OFFSET_X;
    switch (this.mode) {
      case "sleepy": this._renderAwake(now, leftX, rightX); break;
      case "angry": this._renderAngry(now, leftX, rightX); break;
      case "urgent": this._renderUrgent(now, leftX, rightX); break;
      default: this._renderRelaxed(now, leftX, rightX); break;
    }
  }
}

// ------------------------------------------------------------------
// Convenience: attach an EyeScreen to a canvas and start its render
// loop. Returns the instance so callers can drive setMode() from
// whatever data they have (usually /api/workload).
//
// A single shared loop per canvas -- pages that show the eyes twice
// (e.g. the flat preview AND the 3D model's face) should reuse ONE
// instance and let the three.js texture read the same canvas, rather
// than running two loops that can drift out of sync.
// ------------------------------------------------------------------
function mountEyeScreen(canvas) {
  if (!canvas) return null;
  const screen = new EyeScreen(canvas);
  studybotMotion.animate(now => screen.tick(now), () => screen.drawStill());
  return screen;
}

// Polls /api/workload and keeps one or more EyeScreens in the right
// mode. Failures are swallowed on purpose: a backend hiccup shouldn't
// make the eyes snap back to "relaxed" and imply the workload changed.
function syncEyeScreensToWorkload(screens, intervalMs = 8000, onUpdate = null) {
  const list = Array.isArray(screens) ? screens.filter(Boolean) : [screens].filter(Boolean);
  if (!list.length) return;
  async function poll() {
    try {
      const r = await fetch("/api/workload");
      const w = await r.json();
      list.forEach(s => s.setMode(w.mode));
      if (onUpdate) onUpdate(w);
    } catch (e) { /* keep last known mode */ }
  }
  poll();
  setInterval(poll, intervalMs);
}
