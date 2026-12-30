const canvas = document.getElementById('robot-screen');
const ctx = canvas.getContext('2d');
const $status = document.getElementById('preview-status');
const sim = {
  page: 'face', controls: false, recording: false, recordStart: 0,
  minutes: 25, local: null, web: null, timerMenu: false, items: [], listPage: 0,
  detail: null, detailPage: 0, stopSession: null,
  brightness: 100, wifi: true, wifiConnectingUntil: 0, syncUntil: 0, mode: 'relaxed', zapUntil: 0, lastTap: null,
  blinkStart: null, nextBlinkAt: Date.now() + 3800,
  battery: {available: true, connected: true, charging: false, usb: false, percent: 78},
};
const WHITE = '#fff', DIM = '#96918a', AMBER = '#f59e23', RED = '#ee4a63';
function round(x, y, w, h, r, color) {
  ctx.fillStyle = color;
  ctx.beginPath();
  ctx.roundRect(x, y, w, h, r);
  ctx.fill();
}
function circle(x, y, r, color) {
  ctx.beginPath(); ctx.arc(x, y, r, 0, Math.PI * 2); ctx.fillStyle = color; ctx.fill();
}
function line(x1, y1, x2, y2, width, color) {
  ctx.beginPath(); ctx.moveTo(x1, y1); ctx.lineTo(x2, y2);
  ctx.lineWidth = width; ctx.lineCap = 'round'; ctx.strokeStyle = color; ctx.stroke();
}
function smoothText(text, x, y, size, color = WHITE, centered = false, weight = 400, maxWidth = centered ? 236 : 245) {
  ctx.font = `${weight} ${size}px StudyBotTimer, sans-serif`;
  ctx.textAlign = centered ? 'center' : 'left'; ctx.textBaseline = 'alphabetic';
  ctx.fillStyle = color; ctx.fillText(text, x, y, maxWidth);
}
function button(x, y, w, label, color, textColor) {
  round(x, y, w, 60, 30, color);
  smoothText(label, x + w / 2, y + 38, 22, textColor, true, 400, w - 24);
}
function header(title, sub) {
  line(113, 59, 101, 70, 2.8, DIM); line(101, 70, 113, 81, 2.8, DIM);
  smoothText(title, 233, 79, 32, WHITE, true, 500, 250);
  smoothText(sub, 233, 110, 18, DIM, true, 400, 268);
}
function pager(page, pages) {
  if (pages <= 1) return;
  circle(133, 405, 24, '#1d1d20'); circle(333, 405, 24, '#1d1d20');
  const left = page > 0 ? WHITE : '#525257', right = page < pages - 1 ? WHITE : '#525257';
  line(136, 397, 128, 405, 2.8, left); line(128, 405, 136, 413, 2.8, left);
  line(330, 397, 338, 405, 2.8, right); line(338, 405, 330, 413, 2.8, right);
  smoothText(`${page + 1} / ${pages}`, 233, 412, 18, DIM, true);
}
function dateLabel(date) {
  const match = date?.match(/^(\d{4})-(\d{2})-(\d{2})$/);
  const month = match ? Number(match[2]) : 0;
  return month >= 1 && month <= 12 ? `${Number(match[3])} ${['Jan','Feb','Mar','Apr','May','Jun','Jul','Aug','Sep','Oct','Nov','Dec'][month - 1]} ${match[1]}` : date || 'No date';
}
function fitText(value, width, size = 22) {
  ctx.font = `400 ${size}px StudyBotTimer, sans-serif`;
  if (ctx.measureText(value).width <= width) return value;
  let text = value;
  while (text.length && ctx.measureText(text + '...').width > width) text = text.slice(0, -1);
  return text.trimEnd() + '...';
}
function clock(sec) {
  sec = Math.max(0, Math.ceil(sec));
  return `${String(Math.floor(sec / 60)).padStart(2, '0')}:${String(sec % 60).padStart(2, '0')}`;
}
function remaining(timer) { return timer.paused ? timer.left : Math.max(0, (timer.end - Date.now()) / 1000); }
function batteryLabel() {
  const b = sim.battery;
  if (b.available && b.connected && Number.isInteger(b.percent) && b.percent >= 0 && b.percent <= 100) return `${b.percent}%`;
  return b.available && !b.connected && b.usb ? 'USB' : '--%';
}
function batteryStatus() {
  const b = sim.battery, label = batteryLabel(), valid = label.endsWith('%') && label !== '--%';
  const color = b.charging && b.connected ? '#67da9b' : valid && b.percent <= 15 ? RED : '#9b9ba3';
  ctx.fillStyle = '#000'; ctx.fillRect(184, 20, 105, 19);
  round(194, 24, 28, 14, 3, color); round(196, 26, 24, 10, 1, '#000');
  round(222, 28, 3, 6, 1, color);
  if (valid && b.percent > 0) round(198, 28, Math.max(1, Math.round(20 * b.percent / 100)), 6, 1, color);
  if (b.charging && b.connected) {
    line(212, 26, 207, 31, 1.6, WHITE); line(207, 31, 213, 31, 1.6, WHITE); line(213, 31, 208, 36, 1.6, WHITE);
  }
  smoothText(label, 234, 37, 18, color, false, 400, 50);
}
function timerScreen(timer) {
  drawStudyBotTimer(ctx, {
    seconds: remaining(timer), total: timer.total, paused: timer.paused,
    label: timer.label, menu: sim.timerMenu
  });
}
function wrap(value, width = 286) {
  const lines = []; let text = value.trim();
  ctx.font = '400 22px StudyBotTimer, sans-serif';
  while (text.length) {
    let cut = 1;
    while (cut < text.length && ctx.measureText(text.slice(0, cut + 1)).width <= width) cut++;
    if (cut < text.length) { const space = text.lastIndexOf(' ', cut - 1); if (space > 0) cut = space; }
    lines.push(text.slice(0, cut).trim()); text = text.slice(cut).trim();
  }
  return lines;
}
function wifiConnected() { return sim.wifi && Date.now() >= sim.wifiConnectingUntil; }
function wifiMessage() { return !sim.wifi ? 'WiFi disconnected' : wifiConnected() ? 'WiFi connected' : 'WiFi connecting...'; }
function setBrightness(x) {
  sim.brightness = 10 + Math.floor((Math.max(107, Math.min(359, x)) - 107) * 90 / 252);
  draw();
}
function controlArc(cx, cy, radius, start, end, color) {
  ctx.beginPath(); ctx.arc(cx, cy, radius, start * Math.PI / 180, end * Math.PI / 180);
  ctx.lineWidth = 3.6; ctx.lineCap = 'round'; ctx.strokeStyle = color; ctx.stroke();
}
function controlArrow(cx, cy, radius, angle, color) {
  const a = angle * Math.PI / 180, x = cx + radius * Math.cos(a), y = cy + radius * Math.sin(a);
  [-1, 1].forEach(side => line(x, y, x + 8 * Math.sin(a) + side * 6 * Math.cos(a), y - 8 * Math.cos(a) + side * 6 * Math.sin(a), 3.6, color));
}
function controlsScreen() {
  const connected = wifiConnected(), wifiColor = sim.wifi ? '#60aeff' : DIM, syncColor = connected ? '#67da9b' : DIM;
  header('Controls', wifiMessage());
  round(86, 142, 136, 136, 26, sim.wifi ? '#101f30' : '#1d1d20');
  round(244, 142, 136, 136, 26, connected ? '#11241b' : '#1d1d20');
  circle(154, 202, 3, wifiColor);
  controlArc(154, 202, 15, 220, 320, wifiColor); controlArc(154, 202, 27, 220, 320, wifiColor);
  controlArc(312, 192, 20, -45, 120, syncColor); controlArc(312, 192, 20, 135, 300, syncColor);
  controlArrow(312, 192, 20, 120, syncColor); controlArrow(312, 192, 20, 300, syncColor);
  smoothText('WiFi', 154, 238, 22, WHITE, true, 400, 110);
  smoothText('Sync', 312, 238, 22, WHITE, true, 400, 110);
  smoothText(!sim.wifi ? 'Off' : connected ? 'On' : 'Connecting', 154, 262, 18, wifiColor, true, 400, 112);
  smoothText(!connected ? 'Offline' : sim.syncUntil > Date.now() ? 'Syncing...' : 'Synced', 312, 262, 18, syncColor, true, 400, 112);
  round(86, 303, 294, 94, 26, '#1d1d20');
  smoothText('Brightness', 107, 333, 22, WHITE, false, 400, 186);
  smoothText(`${sim.brightness}%`, 337, 332, 18, DIM, true, 400, 50);
  const thumbX = 107 + (sim.brightness - 10) * 252 / 90;
  line(107, 365, 359, 365, 10, '#3c3c40'); line(107, 365, thumbX, 365, 10, '#e6e6eb');
  circle(thumbX, 365, 12, WHITE);
}
function eased(value) { value = Math.max(0, Math.min(1, value)); return value * value * (3 - 2 * value); }
function blinkClosure(elapsed) {
  return elapsed < 80 ? eased(elapsed / 80) : elapsed < 110 ? 1 : 1 - eased((elapsed - 110) / 170);
}
function faceScreen() {
  const now = Date.now(), left = sim.zapUntil - now;
  let closure = 0;
  if (!studybotMotion.reduced && left <= 0 && !sim.recording && !down) {
    if (sim.blinkStart === null && now >= sim.nextBlinkAt) sim.blinkStart = now;
    if (sim.blinkStart !== null) {
      const elapsed = now - sim.blinkStart;
      if (elapsed >= 280) { sim.blinkStart = null; sim.nextBlinkAt = now + 2500 + Math.random() * 3500; }
      else closure = blinkClosure(elapsed);
    }
  } else { sim.blinkStart = null; sim.nextBlinkAt = now + 3800; }
  if (left <= 0 && sim.mode === 'relaxed') {
    const height = Math.max(4, 26 * (1 - 0.85 * closure));
    [133, 333].forEach(x => round(x - 66.3, 225 - height / 2, 132.6, height, height / 2, 'rgb(205,205,215)'));
    return;
  }
  if (left <= 0 && sim.mode === 'angry') {
    [133, 333].forEach(x => {
      const height = 78 * (1 - 0.85 * closure);
      [[78, height, 'rgb(195,120,15)'], [73, Math.max(2, height - 5), 'rgb(250,195,35)']].forEach(([rx, ry, color]) => {
        ctx.beginPath(); ctx.ellipse(x, 225, rx, ry, 0, 0, Math.PI); ctx.closePath(); ctx.fillStyle = color; ctx.fill();
      });
    });
    return;
  }
  if (left <= 0 && sim.mode === 'urgent') {
    const width = 156 * (1 - 0.7 * closure);
    [133, 333].forEach(x => round(x - width / 2, 147, width, 156, Math.min(width, 156) / 2, 'rgb(70,180,255)'));
    return;
  }
  let openness = 60 - 52 * closure;
  if (left > 0) {
    const elapsed = 1600 - left;
    openness = elapsed < 180 ? 60 + 60 * eased(elapsed / 180)
      : elapsed < 1400 ? 120 - 96 * eased((elapsed - 180) / 200)
        : 24 + 36 * eased((elapsed - 1400) / 200);
  }
  [133, 333].forEach(x => { circle(x, 225, 78, WHITE); circle(x, 225 - openness, 78, '#000'); });
  if (left > 200 && left <= 1420) {
    ctx.strokeStyle = WHITE; ctx.lineWidth = 2;
    [[40, 143, 5], [426, 143, 5], [233, 117, 4]].forEach(([x, y, r]) => {
      ctx.beginPath(); ctx.moveTo(x - r, y); ctx.lineTo(x + r, y);
      ctx.moveTo(x, y - r); ctx.lineTo(x, y + r); ctx.stroke();
    });
  }
}
function draw() {
  if (sim.local && remaining(sim.local) <= 0) {
    sim.local = null;
    sim.timerMenu = false;
  }
  if (sim.web && remaining(sim.web) <= 0) {
    sim.web = null;
    sim.timerMenu = false;
  }
  const active = sim.local || sim.web;
  let description = sim.controls ? `Control panel: ${wifiMessage()}. WiFi and Sync buttons. Brightness slider ${sim.brightness}%. Back arrow to close.`
    : sim.page === 'apps' ? 'Apps: Record class, Reminders and exams, Offline timer. Back arrow for face.'
      : sim.page === 'record' ? `Record class: ${sim.recording ? 'Recording ' + clock((Date.now() - sim.recordStart) / 1000) + '. Stop recording.' : 'Ready to record. Record button.'}`
        : sim.page === 'planner' ? 'Reminders: ' + sim.items.slice(sim.listPage * 3, sim.listPage * 3 + 3).map(i => i.subject + ': ' + i.title + ' ' + i.date).join('; ')
          : sim.page === 'detail' ? `${sim.detail.subject}: ${sim.detail.title}. ${sim.detail.notes || ''}`
            : active && (sim.page === 'face' || sim.page === 'local') ? `${sim.local ? 'Offline' : 'Website'} timer: ${clock(remaining(active))}. ${sim.timerMenu ? (active.paused ? 'Resume. Turn off.' : 'Pause. Turn off.') : (active.paused ? 'Paused. Double tap for controls.' : 'Double tap for controls.')}`
              : sim.page === 'local' ? `Offline timer: ${sim.minutes} minutes. Start.`
                : sim.zapUntil > Date.now() ? 'Zap face animation.' : `${faceModeName(sim.mode)} robot face. Swipe sideways for apps. Swipe down from the SD-card edge for controls.${studybotMotion.reduced ? '' : ' Double tap for zap.'}`;
  const badge = !sim.controls && sim.recording && (sim.page === 'face' || (sim.page === 'local' && sim.local));
  if (badge) description += ' Recording. Small red recording dot at the top.';
  description += ` Battery: ${batteryLabel()}.${sim.battery.charging && sim.battery.connected ? ' Charging.' : ''}`;
  canvas.setAttribute('aria-label', description);
  ctx.clearRect(0, 0, 466, 466); ctx.fillStyle = '#000'; ctx.fillRect(0, 0, 466, 466);
  if (sim.controls) { controlsScreen(); batteryStatus(); return; }
  if (sim.page === 'face') {
    if (sim.local) timerScreen(sim.local);
    else if (sim.web) timerScreen(sim.web);
    else faceScreen();
  }
  if (sim.page === 'apps') {
    line(113, 59, 101, 70, 2.8, DIM); line(101, 70, 113, 81, 2.8, DIM);
    smoothText('Apps', 233, 79, 32, WHITE, true, 500);
    [['Record class', 'Record your lesson', RED, '#2c1319'], ['Reminders', 'Tasks and exams', '#48ade5', '#10222c'], ['Offline timer', 'Focus anywhere', AMBER, '#2a1f0f']].forEach((a, i) => {
      const y = 154 + i * 96;
      circle(88, y, 27, a[3]);
      if (i === 0) {
        line(88, y - 11, 88, y + 1, 8, a[2]);
        [[77, y - 3, 77, y + 4], [77, y + 4, 83, y + 10], [83, y + 10, 93, y + 10],
          [93, y + 10, 99, y + 4], [99, y + 4, 99, y - 3], [88, y + 10, 88, y + 16],
          [82, y + 16, 94, y + 16]].forEach(p => line(...p, 2.4, a[2]));
      } else if (i === 1) {
        [[77, y - 14, 99, y - 14], [99, y - 14, 99, y + 14],
          [99, y + 14, 77, y + 14], [77, y + 14, 77, y - 14]].forEach(p => line(...p, 2.4, a[2]));
        for (let k = 0; k < 3; k++) line(82, y - 7 + k * 7, 94, y - 7 + k * 7, 2, a[2]);
      } else {
        circle(88, y, 16, a[2]); circle(88, y, 14, a[3]);
        line(88, y, 88, y - 9, 2.4, a[2]); line(88, y, 95, y + 4, 2.4, a[2]);
      }
      smoothText(a[0], 137, y - 2, 26); smoothText(a[1], 137, y + 25, 18, DIM);
      if (i < 2) line(137, y + 46, 382, y + 46, 1, '#1e1e20');
    });
  }
  if (sim.page === 'record') {
    header('Record class', 'BOOT shortcut');
    ctx.font = '100 120px StudyBotTimer, sans-serif'; ctx.fillStyle = WHITE;
    ctx.textAlign = 'center'; ctx.textBaseline = 'alphabetic';
    ctx.fillText(clock(sim.recording ? (Date.now() - sim.recordStart) / 1000 : 0), 233, 245, 250);
    if (sim.recording) {
      circle(179, 276, 5, RED); smoothText('Recording', 245, 282, 18, DIM, true);
    } else smoothText('Ready to record', 233, 282, 18, DIM, true);
    button(123, 326, 220, sim.recording ? 'Stop recording' : 'Record', '#36151d', '#fa6f85');
  }
  if (sim.page === 'local') {
    if (sim.local) timerScreen(sim.local);
    else {
      header('Offline timer', 'Works offline');
      ctx.font = '100 120px StudyBotTimer, sans-serif'; ctx.fillStyle = WHITE;
      ctx.textAlign = 'center'; ctx.textBaseline = 'alphabetic'; ctx.fillText(clock(sim.minutes * 60), 233, 220, 236);
      circle(143, 280, 28, '#1d1d20'); circle(323, 280, 28, '#1d1d20');
      line(135, 280, 151, 280, 2.8, WHITE); line(315, 280, 331, 280, 2.8, WHITE); line(323, 272, 323, 288, 2.8, WHITE);
      smoothText('minutes', 233, 286, 18, DIM, true);
      button(131, 335, 204, sim.web ? 'Web running' : 'Start', '#2c200f', sim.web ? DIM : AMBER);
      smoothText(sim.web ? 'Stop website timer first' : '1 to 180 minutes', 233, 426, 18, DIM, true, 400, 250);
    }
  }
  if (sim.page === 'planner') {
    header('Reminders', 'Tasks and exams');
    const pages = Math.max(1, Math.ceil(sim.items.length / 3));
    sim.listPage = Math.max(0, Math.min(pages - 1, sim.listPage));
    if (!sim.items.length) smoothText('All caught up', 233, 245, 22, WHITE, true, 400, 286);
    sim.items.slice(sim.listPage * 3, sim.listPage * 3 + 3).forEach((item, i) => {
      const baseline = 142 + i * 80, color = item.kind === 'exam' ? AMBER : '#48ade5';
      smoothText(fitText(`${item.kind === 'exam' ? 'Exam: ' : ''}${item.subject}`, 156), 86, baseline, 22, color, false, 400, 156);
      smoothText(dateLabel(item.date), 330, baseline, 18, DIM, true, 400, 106);
      const lines = wrap(item.title);
      if (lines.length > 2) lines[1] = fitText(lines[1] + '...', 286);
      lines.slice(0, 2).forEach((text, row) => smoothText(text, 86, baseline + 25 + row * 25, 22, WHITE, false, 400, 286));
      line(86, baseline + 63, 380, baseline + 63, 1, '#1e1e20');
    });
    pager(sim.listPage, pages);
  }
  if (sim.page === 'detail') {
    const item = sim.detail; header(item.kind === 'exam' ? 'Exam' : 'Reminder', dateLabel(item.date));
    smoothText(fitText(item.subject, 286, 26), 86, 151, 26, item.kind === 'exam' ? AMBER : '#48ade5', false, 400, 286);
    const notes = wrap(item.notes || '');
    const lines = [...wrap(item.title), ...(notes.length ? ['', ...notes] : [])];
    const pages = Math.max(1, Math.ceil(lines.length / 7));
    sim.detailPage = Math.max(0, Math.min(pages - 1, sim.detailPage));
    lines.slice(sim.detailPage * 7, sim.detailPage * 7 + 7).forEach((text, i) => smoothText(text, 86, 187 + i * 28, 22, WHITE, false, 400, 286));
    pager(sim.detailPage, pages);
  }
  if (badge) circle(233, 88, 10, RED);
  batteryStatus();
}
function openApps() { sim.controls = false; sim.page = 'apps'; sim.zapUntil = 0; sim.lastTap = null; sim.timerMenu = false; draw(); }
function showFace() { sim.controls = false; sim.page = 'face'; sim.lastTap = null; sim.timerMenu = false; draw(); }
function back() { sim.lastTap = null; sim.timerMenu = false; sim.page = sim.page === 'detail' ? 'planner' : sim.page === 'apps' ? 'face' : 'apps'; draw(); }
function record() {
  sim.recording = !sim.recording;
  if (sim.recording) sim.recordStart = Date.now();
  $status.textContent = sim.recording ? 'Preview recording started. Use Stop recording in the app or BOOT to finish.' : 'Preview recording stopped.';
  draw();
}
async function stopWeb() {
  const id = sim.web?.sessionId; if (!id) return;
  sim.stopSession = id; sim.web = null; sim.page = 'face'; draw();
  $status.textContent = 'Sending stop to the website…';
  try { await postJSON('/api/robot/timer/stop', {session_id: id}); $status.textContent = 'Website timer stopped from the robot preview.'; }
  catch (e) { $status.textContent = 'Stop could not reach the preview server. Try again.'; sim.stopSession = null; }
}
function doubleTapped(x, y) {
  const now = Date.now();
  const last = sim.lastTap;
  const matched = !!last && now - last.at <= 400 && Math.abs(x - last.x) < 45 && Math.abs(y - last.y) < 45;
  sim.lastTap = matched ? null : {x, y, at: now};
  return matched;
}
async function toggleWebPause(timer) {
  try {
    await postJSON('/api/robot/timer/pause', {session_id: timer.sessionId, paused: !timer.paused});
    await poll();
  } catch (e) {
    $status.textContent = 'Could not update the website timer.';
  }
}
function tap(x, y) {
  if (sim.controls) {
    if (x >= 60 && x <= 118 && y >= 28 && y <= 91) sim.controls = false;
    else if (x >= 86 && x <= 222 && y >= 142 && y <= 278) {
      sim.wifi = !sim.wifi; sim.wifiConnectingUntil = sim.wifi ? Date.now() + 1500 : 0;
      sim.syncUntil = 0; $status.textContent = sim.wifi ? 'WiFi connecting…' : 'WiFi disconnected';
    } else if (x >= 244 && x <= 380 && y >= 142 && y <= 278 && wifiConnected()) {
      sim.syncUntil = Date.now() + 1500; poll(); $status.textContent = 'Preview reminders and timer refreshed.';
    } else if (x >= 86 && x <= 380 && y >= 345 && y <= 390) setBrightness(x);
    draw(); return;
  }
  const timer = sim.local || sim.web;
  if ((sim.page === 'face' || (sim.page === 'local' && sim.local)) && timer) {
    if (!sim.timerMenu) {
      sim.timerMenu = doubleTapped(x, y);
    } else {
      sim.timerMenu = false;
      if (x >= 126 && x <= 340 && y >= 259 && y <= 319) {
        if (sim.local) sim.local = null;
        else stopWeb();
      } else if (x >= 126 && x <= 340 && y >= 184 && y <= 244) {
        if (!sim.local) toggleWebPause(timer);
        else if (timer.paused) {
          timer.end = Date.now() + timer.left * 1000;
          timer.paused = false;
        } else {
          timer.left = remaining(timer);
          timer.paused = true;
        }
      }
    }
    draw();
    return;
  }
  if (sim.page !== 'face' && x >= 60 && x <= 118 && y >= 28 && y <= 91) { back(); return; }
  if (sim.page === 'face' && !timer) {
    if (!studybotMotion.reduced && doubleTapped(x, y)) {
      sim.zapUntil = Date.now() + 1600;
      $status.textContent = 'Zap animation triggered by a double tap.';
    }
  } else {
    sim.lastTap = null;
    if (sim.page === 'apps') {
      if (y >= 110 && y <= 198) sim.page = 'record';
      else if (y >= 206 && y <= 294) sim.page = 'planner';
      else if (y >= 302 && y <= 390) sim.page = 'local';
    } else if (sim.page === 'record' && x >= 123 && x <= 343 && y >= 326 && y <= 386) record();
    else if (sim.page === 'local' && !sim.local) {
      if ((x - 143) ** 2 + (y - 280) ** 2 <= 32 ** 2) sim.minutes = Math.max(1, sim.minutes - 1);
      else if ((x - 323) ** 2 + (y - 280) ** 2 <= 32 ** 2) sim.minutes = Math.min(180, sim.minutes + 1);
      else if (x >= 131 && x <= 335 && y >= 335 && y <= 395 && !sim.web) {
        sim.local = {end: Date.now() + sim.minutes * 60000, total: sim.minutes * 60, paused: false};
      }
    } else if (sim.page === 'planner') {
      if (y >= 381 && y <= 429) sim.listPage += x > 276 ? 1 : x < 190 ? -1 : 0;
      else if (y >= 121 && y < 361) {
        const item = sim.items[sim.listPage * 3 + Math.floor((y - 121) / 80)];
        if (item) { sim.detail = item; sim.detailPage = 0; sim.page = 'detail'; }
      }
    } else if (sim.page === 'detail' && y >= 381 && y <= 429) sim.detailPage += x > 276 ? 1 : x < 190 ? -1 : 0;
  }
  draw();
}
let down = null;
function screenPoint(e) {
  const r = canvas.getBoundingClientRect();
  return {x: (e.clientX - r.left) * 466 / r.width, y: (e.clientY - r.top) * 466 / r.height};
}
canvas.addEventListener('pointerdown', e => {
  const p = screenPoint(e);
  down = {...p, at: Date.now(), movement: 0, slider: sim.controls && p.x >= 86 && p.x <= 380 && p.y >= 345 && p.y <= 390};
  canvas.setPointerCapture(e.pointerId);
  if (down.slider) setBrightness(p.x);
});
canvas.addEventListener('pointermove', e => {
  if (!down) return;
  const p = screenPoint(e); if (down.slider) { setBrightness(p.x); return; } down.movement = Math.max(down.movement, Math.abs(p.x - down.x), Math.abs(p.y - down.y));
});
canvas.addEventListener('pointercancel', () => { down = null; sim.lastTap = null; });
canvas.addEventListener('pointerup', e => {
  if (!down) return;
  if (down.slider) { setBrightness(screenPoint(e).x); down = null; sim.lastTap = null; return; }
  const {x, y} = screenPoint(e), dx = x - down.x, dy = y - down.y;
  const movement = Math.max(down.movement, Math.abs(dx), Math.abs(dy));
  if (Math.abs(dx) >= 55 && Math.abs(dx) * 10 > Math.abs(dy) * 13) {
    openApps(); $status.textContent = 'App list opened. Tap an app; use the back arrow to return.';
  } else if (dy >= 55 && Math.abs(dy) * 10 > Math.abs(dx) * 13 && down.y <= 155) {
    sim.controls = true; sim.page = 'face'; sim.zapUntil = 0; sim.lastTap = null; sim.timerMenu = false;
    $status.textContent = 'Control panel opened from the SD-card edge. Swipe up or use the back arrow to close.';
  } else if (dy <= -55 && Math.abs(dy) * 10 > Math.abs(dx) * 13 && sim.controls) {
    sim.controls = false; sim.lastTap = null;
  } else if (movement < 30 && Date.now() - down.at <= 500) tap(x, y);
  else { sim.lastTap = null; sim.timerMenu = false; }
  down = null; draw();
});
document.getElementById('apps-preview').onclick = openApps;
document.getElementById('face-preview').onclick = showFace;
document.getElementById('boot-preview').onclick = record;
document.getElementById('battery-preview').onchange = event => {
  const setting = event.target.value;
  sim.battery = {available: setting !== 'unknown', connected: setting !== 'usb', charging: setting === 'charging',
    usb: setting === 'usb' || setting === 'charging', percent: setting === 'low' ? 12 : setting === 'usb' || setting === 'unknown' ? null : 78};
  draw();
};
let pollBusy = false;
async function poll() {
  if (pollBusy || !wifiConnected()) return; pollBusy = true;
  try {
    const [state, tasks, exams] = await Promise.all([
      fetch('/api/robot/timer').then(r => r.json()), fetch('/api/tasks').then(r => r.json()), fetch('/api/exams').then(r => r.json()),
    ]);
    const t = state.timer;
    const pending = tasks.filter(t => !t.done).length;
    sim.mode = pending === 0 ? 'relaxed' : pending <= 2 ? 'sleepy' : pending <= 4 ? 'angry' : 'urgent';
    const currentSession = sim.web?.sessionId;
    sim.web = t.active && t.session_id !== sim.stopSession ? {
      sessionId: t.session_id, end: Date.now() + (t.ends_at - state.server_time) * 1000,
      total: t.total, label: t.label, paused: !!t.paused, left: t.remaining_ms / 1000
    } : null;
    if (!sim.local && currentSession !== sim.web?.sessionId) {
      sim.timerMenu = false;
      sim.lastTap = null;
    }
    sim.items = [...tasks.map(t => ({kind: 'reminder', subject: t.subject, title: t.title, date: t.due_date, notes: t.submission_format})), ...exams.map(e => ({kind: 'exam', subject: e.subject, title: e.title, date: e.exam_date, notes: e.notes}))].sort((a, b) => (a.date || '9999').localeCompare(b.date || '9999'));
    draw();
  } catch (e) {} finally { pollBusy = false; }
}
let idleRefresh;
studybotMotion.animate(draw, reduced => {
  clearInterval(idleRefresh);
  if (reduced) {
    sim.zapUntil = 0;
    sim.lastTap = null;
    idleRefresh = setInterval(draw, 1000);
  }
  draw();
});
poll();
setInterval(poll, 2000);
