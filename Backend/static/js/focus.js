// The server stores one deadline. Browser and robot count down from it.
const state = { phase: 'idle', startedAt: null, pausedRemainingMs: null, durationMs: 25 * 60000,
  sessionStartIso: null, sessionId: null, serverSaved: false, finishing: false };
const CIRC = 2 * Math.PI * 88;
let commandQueue = Promise.resolve();
let pendingCommands = 0;
let polling = false;
let resetVersion = 0;
const focusView = {active: false, away: false};
function focusMessage(text) {
  $('focus-status').textContent = text;
  $('focus-notice').hidden = !text;
  $('return-focus-btn').hidden = !text || !document.documentElement.requestFullscreen || !!document.fullscreenElement;
}
async function enterFocusView() {
  focusView.active = true;
  focusView.away = false;
  document.body.classList.add('zen');
  $('zen-btn').textContent = 'Exit focus view';
  focusMessage('');
  try {
    if (!document.fullscreenElement) {
      if (!document.documentElement.requestFullscreen) throw new Error('fullscreen unavailable');
      await document.documentElement.requestFullscreen();
    }
  } catch (e) {
    if (focusView.active) focusMessage('Focus view is on. You can continue using the timer here.');
  }
  // Stop or Reset can be pressed while the browser is opening fullscreen.
  if (!focusView.active && document.fullscreenElement) {
    try { await document.exitFullscreen(); } catch (e) {}
  }
}
function leaveFocusView() {
  focusView.active = false;
  focusView.away = false;
  document.body.classList.remove('zen');
  $('zen-btn').textContent = 'Focus view';
  focusMessage('');
  if (document.fullscreenElement && document.exitFullscreen) document.exitFullscreen().catch(() => {});
}
document.addEventListener('visibilitychange', () => {
  if (!focusView.active || state.phase !== 'work') return;
  if (document.hidden) focusView.away = true;
  else if (focusView.away) {
    focusView.away = false;
    focusMessage('Welcome back. Check your timer below.');
    render();
  }
});
document.addEventListener('fullscreenchange', () => {
  if (!focusView.active) return;
  if (document.fullscreenElement) focusMessage('');
  else if (!document.hidden) focusMessage('You can return to focus view at any time.');
});
function mirrorNote(text) { $('robot-mirror').textContent = text; }
function queueCommand(fn) {
  pendingCommands++;
  const result = commandQueue.then(fn);
  commandQueue = result.catch(() => {}).finally(() => { pendingCommands--; });
  return result;
}
function fmtClock(ms) {
  const seconds = Math.max(0, Math.ceil(ms / 1000));
  return `${String(Math.floor(seconds / 60)).padStart(2, '0')}:${String(seconds % 60).padStart(2, '0')}`;
}
function workMinutes() { return Math.min(180, Math.max(1, parseInt($('f-work').value, 10) || 25)); }
function breakMinutes() { return Math.min(60, Math.max(1, parseInt($('f-break').value, 10) || 5)); }
function remainingTime() {
  if (state.phase === 'idle') return state.durationMs;
  return state.pausedRemainingMs ?? Math.max(0, state.durationMs - (Date.now() - state.startedAt));
}
function applyServerClock(timer, serverTime) {
  state.pausedRemainingMs = timer.paused ? timer.remaining_ms : null;
  const remaining = state.pausedRemainingMs ?? Math.max(0, timer.ends_at - serverTime) * 1000;
  state.startedAt = Date.now() - (state.durationMs - remaining);
}
function render() {
  const remaining = remainingTime();
  $('time').textContent = fmtClock(remaining);
  $('dial-prog').setAttribute('stroke-dashoffset', String(CIRC * (state.durationMs ? 1 - remaining / state.durationMs : 0)));
  $('phase').textContent = state.pausedRemainingMs !== null ? 'paused' : state.phase === 'work' ? 'focusing' : state.phase === 'break' ? 'break' : 'ready';
  $('dial').classList.toggle('break', state.phase === 'break');
  $('start-btn').disabled = state.phase !== 'idle' || state.finishing;
  $('stop-btn').disabled = state.phase === 'idle' || state.finishing;
  if (state.phase !== 'idle' && remaining <= 0 && !state.finishing) finishPhase(true);
}
function beginPhase(phase, minutes) {
  state.phase = phase;
  state.durationMs = minutes * 60000;
  state.startedAt = Date.now();
  state.pausedRemainingMs = null;
  state.sessionId = crypto.randomUUID();
  state.serverSaved = false;
  if (phase === 'work') state.sessionStartIso = new Date().toISOString();
  const sessionId = state.sessionId;
  const startedAt = state.startedAt;
  const durationMs = state.durationMs;
  mirrorNote('Sending timer to the robot…');
  render();
  queueCommand(async () => {
    const data = await postJSON('/api/robot/timer', {
      action: 'start', session_id: sessionId,
      remaining: Math.max(0, Math.ceil((durationMs - (Date.now() - startedAt)) / 1000)),
      total: durationMs / 1000, label: phase === 'work' ? 'FOCUS' : 'BREAK'
    });
    if (state.sessionId === sessionId && state.phase !== 'idle') {
      state.serverSaved = true;
      // Measure server time at receipt; frequent reads correct network drift.
      applyServerClock(data.timer, data.server_time);
      mirrorNote('Timer saved. Robot updates on its next sync.');
    }
  }).catch(() => mirrorNote('Timer is running here. Server connection failed; robot sync is unavailable.'));
}
function stopRobotTimer(sessionId) {
  mirrorNote('Sending stop to the robot…');
  // Queue behind any in-flight start. Retry stops until acknowledged, even
  // when no robot has ever been reachable directly from the laptop.
  return queueCommand(async () => {
    for (;;) {
      try {
        await postJSON('/api/robot/timer/stop', sessionId ? {session_id: sessionId} : {});
        mirrorNote('Stop saved. Robot clears the timer on its next sync.');
        return;
      } catch (e) {
        mirrorNote('Robot stop pending. Reconnecting to the server…');
        await new Promise(resolve => setTimeout(resolve, 2000));
      }
    }
  });
}
async function finishPhase(ranOut, remotelyStopped = false, remainingAtStop = null) {
  if (state.phase === 'idle' || state.finishing) return;
  state.finishing = true;
  const version = resetVersion;
  const wasWork = state.phase === 'work';
  const plannedMs = state.durationMs;
  const remainingMs = remainingAtStop === null ? remainingTime() : remainingAtStop * 1000;
  const actualSeconds = ranOut ? plannedMs / 1000 : Math.max(0, Math.round((plannedMs - remainingMs) / 1000));
  const startedIso = state.sessionStartIso;
  const sessionId = state.sessionId;
  const subject = $('f-subject').value.trim() || null;
  const taskId = $('f-task').value ? Number($('f-task').value) : null;
  state.phase = 'idle';
  leaveFocusView();
  state.startedAt = null;
  state.pausedRemainingMs = null;
  state.serverSaved = false;
  state.durationMs = (wasWork && ranOut ? breakMinutes() : workMinutes()) * 60000;
  if (!remotelyStopped) stopRobotTimer(sessionId);
  else mirrorNote('Stopped from the robot or another browser.');
  render();
  let note = wasWork ? 'Too short to log.' : 'Break over.';
  if (wasWork && actualSeconds >= 30) {
    try {
      await postJSON('/api/focus-sessions', {started_at: startedIso, ended_at: new Date().toISOString(),
        planned_minutes: Math.round(plannedMs / 60000), actual_seconds: actualSeconds,
        subject, task_id: taskId, completed: !!ranOut, timer_session_id: sessionId});
      note = ranOut ? `Logged ${Math.round(actualSeconds / 60)} min. Take a break.` : `Stopped early. Logged ${Math.round(actualSeconds / 60)} min.`;
      loadTodayCount();
    } catch (e) { note = 'Session finished, but saving it failed: ' + e.message; }
  }
  state.finishing = false;
  if (version !== resetVersion) { render(); return; }
  $('note').textContent = note;
  if (wasWork && ranOut) beginPhase('break', breakMinutes());
  render();
}
async function pollTimer() {
  if (polling || pendingCommands || state.finishing) return;
  polling = true;
  const version = resetVersion;
  const sessionId = state.sessionId;
  try {
    const response = await fetch('/api/robot/timer', {cache: 'no-store'});
    if (!response.ok) throw new Error('server unavailable');
    const data = await response.json();
    if (pendingCommands || state.finishing || version !== resetVersion || sessionId !== state.sessionId) return;
    const timer = data.timer;
    if (state.phase !== 'idle' && state.serverSaved && (!timer.active || timer.session_id !== state.sessionId)) {
      // At the natural deadline, render() owns completion and the break.
      if (timer.just_finished && timer.session_id === state.sessionId) finishPhase(true);
      else finishPhase(false, true, timer.session_id === state.sessionId ? timer.remaining_at_stop ?? null : null);
    } else if (timer.active && (state.phase === 'idle' || timer.session_id === state.sessionId)) {
      const restoring = state.phase === 'idle';
      state.phase = timer.label === 'BREAK' ? 'break' : 'work';
      state.sessionId = timer.session_id;
      state.serverSaved = true;
      state.durationMs = timer.total * 1000;
      applyServerClock(timer, data.server_time);
      if (restoring) state.sessionStartIso = new Date(state.startedAt).toISOString();
      mirrorNote(timer.paused ? 'Paused on the robot.' : data.device.online
        ? 'Robot connected · timer synced' : 'Timer saved · waiting for robot connection');
    }
    render();
  } catch (e) { /* Keep the local clock through a temporary connection loss. */ }
  finally { polling = false; }
}
$('start-btn').addEventListener('click', () => {
  if ($('focus-enabled').checked) enterFocusView();
  beginPhase('work', workMinutes()); $('note').textContent = '';
});
$('stop-btn').addEventListener('click', () => finishPhase(false));
$('reset-btn').addEventListener('click', () => {
  resetVersion++;
  const sessionId = state.sessionId;
  state.phase = 'idle'; state.startedAt = null; state.pausedRemainingMs = null; state.serverSaved = false;
  leaveFocusView();
  state.durationMs = workMinutes() * 60000;
  $('note').textContent = '';
  stopRobotTimer(sessionId);
  render();
});
$('f-work').addEventListener('change', () => { if (state.phase === 'idle') { state.durationMs = workMinutes() * 60000; render(); } });
$('zen-btn').addEventListener('click', () => { if (focusView.active) leaveFocusView(); else enterFocusView(); });
$('return-focus-btn').addEventListener('click', enterFocusView);
window.addEventListener('beforeunload', e => { if (state.phase === 'work' || pendingCommands) { e.preventDefault(); e.returnValue = ''; } });
async function loadTaskOptions() {
  try {
    const tasks = await (await fetch('/api/tasks')).json();
    for (const t of tasks) { const o = document.createElement('option'); o.value = t.id; o.textContent = `${t.subject}: ${t.title}`; $('f-task').appendChild(o); }
    const subjects = [...new Set(tasks.map(t => t.subject).filter(Boolean))];
    $('subject-list').innerHTML = subjects.map(s => `<option value="${esc(s)}">`).join('');
  } catch (e) {}
}
async function loadTodayCount() {
  try {
    const sessions = await (await fetch('/api/focus-sessions')).json();
    const today = new Date().toISOString().slice(0, 10);
    $('today-count').textContent = sessions.filter(s => (s.started_at || '').slice(0, 10) === today).length;
  } catch (e) {}
}
render(); loadTaskOptions(); loadTodayCount(); pollTimer();
setInterval(render, 250);
setInterval(pollTimer, 2000);
