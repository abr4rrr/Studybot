const canvas = document.getElementById('robot-screen');
const ctx = canvas.getContext('2d');
const $status = document.getElementById('preview-status');
const sim = {
  page: 'face', controls: false, recording: false, recordStart: 0,
  minutes: 25, local: null, web: null, items: [], listPage: 0,
  detail: null, detailPage: 0, stopSession: null,
  brightness: 2, sound: 2, wifi: true, mode: 'relaxed', zapUntil: 0, lastTap: null,
};
const WHITE = '#fff', DIM = '#96918a', AMBER = '#f59e23', RED = '#ee4a63';
function txt(text, x, y, size = 2, color = WHITE, center = false) {
  ctx.fillStyle = color;
  ctx.font = `${8 * size}px monospace`;
  ctx.textAlign = center ? 'center' : 'left';
  ctx.textBaseline = 'top';
  ctx.fillText(text, x, y);
}
function round(x, y, w, h, r, color) {
  ctx.fillStyle = color;
  ctx.beginPath();
  ctx.roundRect(x, y, w, h, r);
  ctx.fill();
}
function circle(x, y, r, color) {
  ctx.beginPath(); ctx.arc(x, y, r, 0, Math.PI * 2); ctx.fillStyle = color; ctx.fill();
}
function button(x, y, w, label, color = '#3c3e46') {
  round(x, y, w, 48, 18, color); txt(label, x + w / 2, y + 16, 2, WHITE, true);
}
function header(title, sub) {
  txt('‹', 99, 47, 4); txt(title, 233, 40, 3, WHITE, true); txt(sub, 233, 82, 2, DIM, true);
}
function clock(sec) {
  sec = Math.max(0, Math.ceil(sec));
  return `${String(Math.floor(sec / 60)).padStart(2, '0')}:${String(sec % 60).padStart(2, '0')}`;
}
function remaining(timer) { return timer.paused ? timer.left : Math.max(0, (timer.end - Date.now()) / 1000); }
function timerScreen(timer, local) {
  const fraction = Math.min(1, remaining(timer) / timer.total);
  ctx.lineWidth = 34; ctx.strokeStyle = '#262421'; ctx.lineCap = 'round';
  ctx.beginPath(); ctx.arc(233, 212, 178, 0, Math.PI * 2); ctx.stroke();
  ctx.strokeStyle = AMBER;
  if (fraction > 0) {
    ctx.beginPath(); ctx.arc(233, 212, 178, -Math.PI / 2, -Math.PI / 2 + Math.PI * 2 * fraction); ctx.stroke();
  }
  txt(`${Math.round(timer.total / 60)} MIN`, 233, 120, 3, DIM, true);
  txt(clock(remaining(timer)), 233, 180, 7, WHITE, true);
  txt(local ? 'OFFLINE' : timer.label, 233, 256, 3, AMBER, true);
  button(100, 305, 123, local ? (timer.paused ? 'Resume' : 'Pause') : 'Stop');
  button(244, 305, 122, 'Reset', '#6f3e28');
  txt(local ? 'Offline - swipe for apps' : 'Website - swipe for apps', 233, 393, 2, DIM, true);
}
function wrap(value, width = 24) {
  const lines = []; let text = value;
  while (text.length) {
    let n = Math.min(width, text.length);
    if (n < text.length) { const i = text.lastIndexOf(' ', n); if (i > 8) n = i; }
    lines.push(text.slice(0, n)); text = text.slice(n).trim();
  }
  return lines;
}
function controlsScreen() {
  [[75, sim.brightness, '☀', '#ffc83c'], [183, sim.sound, sim.sound ? '♪' : '×', '#78c8f0']].forEach(([x, level, icon, color]) => {
    round(x, 75, 94, 316, 47, '#5a7370');
    const height = 316 * (level + 1) / 3;
    round(x, 391 - height, 94, height, 47, '#e6f5f0');
    txt(icon, x + 47, 329, 5, color, true);
  });
  [[75, sim.wifi ? '#468ce6' : '#6e6e6e', '⌁'], [187, '#28c864', '↻'], [299, '#4b4e55', '×']].forEach(([y, color, icon]) => {
    round(291, y, 100, 92, 22, color); txt(icon, 341, y + 24, 5, WHITE, true);
  });
}
function faceScreen() {
  const left = sim.zapUntil - Date.now();
  if (left <= 0 && sim.mode === 'relaxed') {
    [133, 333].forEach(x => round(x - 66, 212, 132, 26, 13, 'rgb(205,205,215)'));
    return;
  }
  if (left <= 0 && sim.mode === 'angry') {
    [133, 333].forEach(x => {
      circle(x, 225, 78, 'rgb(195,120,15)'); circle(x, 225, 73, 'rgb(250,195,35)');
      ctx.fillStyle = '#000'; ctx.fillRect(x - 80, 145, 160, 80);
    });
    return;
  }
  if (left <= 0 && sim.mode === 'urgent') {
    [133, 333].forEach(x => circle(x, 225, 78, 'rgb(70,180,255)'));
    return;
  }
  let openness = 60;
  if (left > 0) {
    const elapsed = 1600 - left;
    openness = elapsed < 180 ? 60 + 60 * elapsed / 180
      : elapsed < 1400 ? 120 - 96 * Math.min(1, (elapsed - 180) / 200)
        : 24 + 36 * (elapsed - 1400) / 200;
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
  const active = sim.local || sim.web;
  let description = sim.controls ? 'Control panel: brightness, sound, WiFi, sync and close.'
    : sim.page === 'apps' ? 'Apps: Record class, Reminders and exams, Offline timer. Back arrow for face.'
      : sim.page === 'record' ? `Record class: ${sim.recording ? 'Recording ' + clock((Date.now() - sim.recordStart) / 1000) + '. Stop recording.' : 'Ready to record. Record button.'}`
        : sim.page === 'planner' ? 'Reminders: ' + sim.items.slice(sim.listPage * 3, sim.listPage * 3 + 3).map(i => i.subject + ': ' + i.title + ' ' + i.date).join('; ')
          : sim.page === 'detail' ? `${sim.detail.subject}: ${sim.detail.title}. ${sim.detail.notes || ''}`
            : active && (sim.page === 'face' || sim.page === 'local') ? `${sim.local ? 'Offline' : 'Website'} timer: ${clock(remaining(active))}. ${active.paused ? 'Paused. Resume.' : sim.local ? 'Pause.' : 'Stop.'} Reset.`
              : sim.page === 'local' ? `Offline timer: ${sim.minutes} minutes. Start.`
                : sim.zapUntil > Date.now() ? 'Zap face animation.' : `${sim.mode === 'sleepy' ? 'Awake' : sim.mode} robot face. Swipe sideways for apps. Swipe down from the SD-card edge for controls. Double tap for zap.`;
  const badge = !sim.controls && sim.recording && (sim.page === 'face' || (sim.page === 'local' && sim.local));
  if (badge) description += ' Recording. Small red recording dot at the top.';
  canvas.setAttribute('aria-label', description);
  ctx.clearRect(0, 0, 466, 466); ctx.fillStyle = '#000'; ctx.fillRect(0, 0, 466, 466);
  if (sim.controls) { controlsScreen(); return; }
  if (sim.page === 'face') {
    if (sim.local) timerScreen(sim.local, true);
    else if (sim.web) timerScreen(sim.web, false);
    else faceScreen();
  }
  if (sim.page === 'apps') {
    header('Apps', 'Back arrow for face');
    [['Record class', 'Start / stop recording', RED, '●'], ['Reminders', 'Assignments & exams', '#48ade5', '≡'], ['Offline timer', 'Works without WiFi', AMBER, '◷']].forEach((a, i) => {
      const y = 119 + i * 99;
      circle(88, y + 32, 31, a[2]); txt(a[3], 88, y + 10, 4, WHITE, true);
      txt(a[0], 132, y + 8, 3); txt(a[1], 132, y + 42, 1.5, DIM);
    });
  }
  if (sim.page === 'record') {
    header('Record class', 'BOOT is a shortcut'); circle(233, 166, 42, RED);
    if (sim.recording) round(217, 150, 32, 32, 4, WHITE); else circle(233, 166, 14, WHITE);
    txt(clock(sim.recording ? (Date.now() - sim.recordStart) / 1000 : 0), 233, 225, 5, WHITE, true);
    txt(sim.recording ? 'Recording to SD' : 'Ready to record', 233, 279, 2, DIM, true);
    button(119, 326, 228, sim.recording ? 'Stop recording' : 'Record', RED);
    txt('Tap to start or stop', 233, 400, 2, DIM, true);
  }
  if (sim.page === 'local') {
    if (sim.local) timerScreen(sim.local, true);
    else {
      header('Offline timer', 'No WiFi needed'); txt(clock(sim.minutes * 60), 233, 161, 7, WHITE, true);
      button(102, 247, 100, '-1'); button(264, 247, 100, '+1');
      button(131, 326, 204, sim.web ? 'Web running' : 'Start', sim.web ? '#41434a' : '#d88517');
      txt(sim.web ? 'Stop website timer first' : '1 to 180 minutes', 233, 401, 2, DIM, true);
    }
  }
  if (sim.page === 'planner') {
    header('Reminders', 'Assignments & exams');
    const pages = Math.max(1, Math.ceil(sim.items.length / 3));
    sim.listPage = Math.max(0, Math.min(pages - 1, sim.listPage));
    if (!sim.items.length) txt('All caught up', 233, 213, 2, WHITE, true);
    sim.items.slice(sim.listPage * 3, sim.listPage * 3 + 3).forEach((item, i) => {
      const y = 119 + i * 83;
      round(68, y, 330, 73, 15, '#16181f');
      txt(`${item.kind === 'exam' ? 'EXAM' : 'DUE'} ${item.date || 'No date'}`, 84, y + 8, 2, item.kind === 'exam' ? AMBER : '#48ade5');
      const title = `${item.subject}: ${item.title}`;
      txt(title.length > 24 ? title.slice(0, 22) + '..' : title, 84, y + 36, 2);
    });
    button(96, 381, 80, '<'); button(290, 381, 80, '>'); txt(`${sim.listPage + 1}/${pages}`, 233, 397, 2, WHITE, true);
  }
  if (sim.page === 'detail') {
    const item = sim.detail; header(item.kind === 'exam' ? 'Exam' : 'Reminder', item.date || 'No date');
    const lines = [...wrap(item.subject), ...wrap(item.title), ...wrap(item.notes || '')];
    const pages = Math.max(1, Math.ceil(lines.length / 7));
    sim.detailPage = Math.max(0, Math.min(pages - 1, sim.detailPage));
    lines.slice(sim.detailPage * 7, sim.detailPage * 7 + 7).forEach((line, i) => txt(line, 88, 128 + i * 30, 2));
    button(96, 381, 80, '<'); button(290, 381, 80, '>'); txt(`${sim.detailPage + 1}/${pages}`, 233, 397, 2, WHITE, true);
  }
  if (badge) circle(233, 88, 10, RED);
}
function openApps() { sim.controls = false; sim.page = 'apps'; sim.zapUntil = 0; sim.lastTap = null; draw(); }
function showFace() { sim.controls = false; sim.page = 'face'; sim.lastTap = null; draw(); }
function back() { sim.lastTap = null; sim.page = sim.page === 'detail' ? 'planner' : sim.page === 'apps' ? 'face' : 'apps'; draw(); }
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
function tap(x, y) {
  if (sim.controls) {
    if (y >= 75 && y <= 391 && x >= 75 && x <= 169) sim.brightness = (sim.brightness + 1) % 3;
    else if (y >= 75 && y <= 391 && x >= 183 && x <= 277) sim.sound = (sim.sound + 1) % 3;
    else if (x >= 291 && x <= 391 && y >= 75 && y <= 167) sim.wifi = !sim.wifi;
    else if (x >= 291 && x <= 391 && y >= 187 && y <= 279) { poll(); $status.textContent = 'Preview reminders and timer refreshed.'; }
    else sim.controls = false;
    draw(); return;
  }
  const timer = sim.local || sim.web;
  if ((sim.page === 'face' || (sim.page === 'local' && sim.local)) && timer && y >= 304 && y <= 358) {
    if (x >= 100 && x <= 223) {
      if (sim.local) {
        const t = sim.local;
        if (t.paused) { t.end = Date.now() + t.left * 1000; t.paused = false; }
        else { t.left = remaining(t); t.paused = true; }
      } else stopWeb();
    } else if (x >= 244 && x <= 366) { if (sim.local) { sim.local = null; sim.page = 'local'; } else stopWeb(); }
    draw(); return;
  }
  if (sim.page !== 'face' && x >= 60 && x <= 118 && y >= 28 && y <= 91) { back(); return; }
  if (sim.page === 'face' && !timer) {
    const now = Date.now(), last = sim.lastTap;
    if (last && now - last.at <= 400 && Math.abs(x - last.x) < 45 && Math.abs(y - last.y) < 45) {
      sim.zapUntil = now + 1600; sim.lastTap = null; $status.textContent = 'Zap animation triggered by a double tap.';
    } else sim.lastTap = {x, y, at: now};
  } else {
    sim.lastTap = null;
    if (sim.page === 'apps') {
      if (y >= 115 && y <= 203) sim.page = 'record';
      else if (y >= 215 && y <= 302) sim.page = 'planner';
      else if (y >= 314 && y <= 405) sim.page = 'local';
    } else if (sim.page === 'record' && x >= 119 && x <= 347 && y >= 326 && y <= 374) record();
    else if (sim.page === 'local' && !sim.local) {
      if (y >= 247 && y <= 295) {
        if (x >= 102 && x <= 202) sim.minutes = Math.max(1, sim.minutes - 1);
        if (x >= 264 && x <= 364) sim.minutes = Math.min(180, sim.minutes + 1);
      } else if (x >= 131 && x <= 335 && y >= 326 && y <= 374 && !sim.web) {
        sim.local = {end: Date.now() + sim.minutes * 60000, total: sim.minutes * 60, paused: false};
      }
    } else if (sim.page === 'planner') {
      if (y >= 381 && y <= 429) sim.listPage += x > 276 ? 1 : x < 190 ? -1 : 0;
      else if (y >= 119 && y < 368) {
        const item = sim.items[sim.listPage * 3 + Math.floor((y - 119) / 83)];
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
  down = {...screenPoint(e), at: Date.now(), movement: 0}; canvas.setPointerCapture(e.pointerId);
});
canvas.addEventListener('pointermove', e => {
  if (!down) return;
  const p = screenPoint(e); down.movement = Math.max(down.movement, Math.abs(p.x - down.x), Math.abs(p.y - down.y));
});
canvas.addEventListener('pointercancel', () => { down = null; sim.lastTap = null; });
canvas.addEventListener('pointerup', e => {
  if (!down) return;
  const {x, y} = screenPoint(e), dx = x - down.x, dy = y - down.y;
  const movement = Math.max(down.movement, Math.abs(dx), Math.abs(dy));
  if (Math.abs(dx) >= 55 && Math.abs(dx) * 10 > Math.abs(dy) * 13) {
    openApps(); $status.textContent = 'App list opened. Tap an app; use the back arrow to return.';
  } else if (dy >= 55 && Math.abs(dy) * 10 > Math.abs(dx) * 13 && down.y <= 155) {
    sim.controls = true; sim.page = 'face'; sim.zapUntil = 0; sim.lastTap = null;
    $status.textContent = 'Control panel opened from the SD-card edge. Swipe up or tap × to close.';
  } else if (dy <= -55 && Math.abs(dy) * 10 > Math.abs(dx) * 13 && sim.controls) {
    sim.controls = false; sim.lastTap = null;
  } else if (movement < 30 && Date.now() - down.at <= 500) tap(x, y);
  else sim.lastTap = null;
  down = null; draw();
});
document.getElementById('apps-preview').onclick = openApps;
document.getElementById('face-preview').onclick = showFace;
document.getElementById('boot-preview').onclick = record;
let pollBusy = false;
async function poll() {
  if (pollBusy) return; pollBusy = true;
  try {
    const [state, tasks, exams] = await Promise.all([
      fetch('/api/robot/timer').then(r => r.json()), fetch('/api/tasks').then(r => r.json()), fetch('/api/exams').then(r => r.json()),
    ]);
    const t = state.timer;
    const pending = tasks.filter(t => !t.done).length;
    sim.mode = pending === 0 ? 'relaxed' : pending <= 2 ? 'sleepy' : pending <= 4 ? 'angry' : 'urgent';
    sim.web = t.active && t.session_id !== sim.stopSession ? {sessionId: t.session_id, end: Date.now() + (t.ends_at - state.server_time) * 1000, total: t.total, label: t.label, paused: false} : null;
    sim.items = [...tasks.map(t => ({kind: 'reminder', subject: t.subject, title: t.title, date: t.due_date, notes: t.submission_format})), ...exams.map(e => ({kind: 'exam', subject: e.subject, title: e.title, date: e.exam_date, notes: e.notes}))].sort((a, b) => (a.date || '9999').localeCompare(b.date || '9999'));
    draw();
  } catch (e) {} finally { pollBusy = false; }
}
draw(); poll(); setInterval(poll, 2000); setInterval(draw, 50);
