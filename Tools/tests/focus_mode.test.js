const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const elements = {}, docEvents = {}, classes = new Set();
function element(id) {
  return elements[id] ??= {value: '', checked: true, hidden: false, textContent: '', listeners: {},
    addEventListener(event, fn) { this.listeners[event] = fn; },
    setAttribute() {}, appendChild() {},
    classList: {toggle() {}, add() {}, remove() {}}};
}
element('f-work').value = '25'; element('f-break').value = '5';
let now = 1000000, sequence = 0, requests = 0;
let serverTimer = {active: false};
const commands = [];
const document = {hidden: false, fullscreenElement: null,
  getElementById: element, createElement: () => ({}),
  addEventListener: (name, fn) => { docEvents[name] = fn; },
  body: {classList: {add: name => classes.add(name), remove: name => classes.delete(name)}},
  documentElement: {},
  async exitFullscreen() { this.fullscreenElement = null; docEvents.fullscreenchange(); },
};
document.documentElement.requestFullscreen = async () => {
  requests++; document.fullscreenElement = {}; docEvents.fullscreenchange();
};
const context = vm.createContext({document, $: element, esc: String,
  Date: class extends Date { static now() { return now; } },
  crypto: {randomUUID: () => `test-${++sequence}`},
  window: {addEventListener() {}}, setInterval() {}, setTimeout,
  async postJSON(url, body) {
    commands.push({url, body});
    if (url === '/api/robot/timer') serverTimer = {active: true, session_id: body.session_id,
      label: body.label, total: body.total, ends_at: now / 1000 + body.remaining};
    if (url === '/api/robot/timer/stop') serverTimer = {...serverTimer, active: false};
    return {timer: serverTimer, server_time: now / 1000};
  },
  async fetch(url) { return {ok: true, json: async () => url.endsWith('/timer')
    ? {timer: serverTimer, server_time: now / 1000, device: {online: true}} : []}; },
});
const run = code => vm.runInContext(code, context);
const settle = () => new Promise(resolve => setImmediate(resolve));
const click = id => element(id).listeners.click();

async function main() {
  vm.runInContext(fs.readFileSync(path.join(__dirname, '../../Backend/static/js/focus.js'), 'utf8'), context);
  await settle();
  click('start-btn'); await settle();
  assert.equal(run('state.phase'), 'work');
  assert(classes.has('zen') && document.fullscreenElement);
  const deadline = run('state.startedAt + state.durationMs');
  const savedCommands = commands.length;
  document.hidden = true; docEvents.visibilitychange();
  now += 10000;
  document.fullscreenElement = null; docEvents.fullscreenchange();
  document.hidden = false; docEvents.visibilitychange();
  assert.match(element('focus-status').textContent, /Welcome back/);
  assert.equal(run('state.startedAt + state.durationMs'), deadline, 'Switching away must preserve the deadline.');
  assert.equal(commands.length, savedCommands, 'Switching tabs must not send Stop or restart commands.');
  assert.equal(element('time').textContent, '24:50');
  assert(!element('return-focus-btn').hidden);
  await click('return-focus-btn');
  assert(document.fullscreenElement && element('focus-notice').hidden);
  click('zen-btn');
  assert(!classes.has('zen') && !document.fullscreenElement);
  assert.equal(run('state.phase'), 'work', 'Exit focus view must not stop the timer.');
  click('reset-btn'); await settle();
  assert.equal(run('state.phase'), 'idle');
  assert(!serverTimer.active && !run('focusView.active'));

  document.documentElement.requestFullscreen = async () => { throw new Error('not supported'); };
  click('start-btn'); await settle();
  assert.equal(run('state.phase'), 'work', 'Fullscreen rejection must not prevent a focus session.');
  assert(classes.has('zen') && !element('focus-notice').hidden);
  await click('stop-btn'); await settle();
  assert(!serverTimer.active && !classes.has('zen'));

  element('focus-enabled').checked = false;
  click('start-btn'); await settle();
  assert.equal(run('state.phase'), 'work');
  assert(!classes.has('zen'));
  click('reset-btn'); await settle();
  assert(!serverTimer.active);

  let resolveFullscreen;
  element('focus-enabled').checked = true;
  document.documentElement.requestFullscreen = () => new Promise(resolve => {
    resolveFullscreen = () => { document.fullscreenElement = {}; docEvents.fullscreenchange(); resolve(); };
  });
  click('start-btn'); click('reset-btn');
  resolveFullscreen(); await settle();
  assert(!document.fullscreenElement && !classes.has('zen'), 'A late fullscreen request must not undo Reset.');
  assert(!serverTimer.active);
  element('focus-enabled').checked = false;
  click('start-btn'); await settle();
  now += 42000;
  serverTimer = {...serverTimer, paused: true, ends_at: null, remaining_ms: 1458000};
  await run('pollTimer()');
  assert.equal(element('phase').textContent, 'paused');
  now += 36000;
  run('render()');
  assert.equal(element('time').textContent, '24:18', 'Paused countdown must stay fixed.');
  serverTimer = {...serverTimer, paused: false, ends_at: now / 1000 + 1458};
  await run('pollTimer()');
  now += 5000;
  run('render()');
  assert.equal(element('time').textContent, '24:13', 'Resume counts from the frozen time.');
  serverTimer = {...serverTimer, active: false, remaining_at_stop: 1453};
  now += 1500;
  await run('pollTimer()'); await settle();
  const logged = commands.filter(command => command.url === '/api/focus-sessions').at(-1);
  assert.equal(logged.body.actual_seconds, 47, 'The study log excludes paused time and stop polling delay.');
  assert.equal(logged.body.completed, false);
  console.log('Focus mode keeps the deadline across tab switches; exit, reset, stop, opt-out, fullscreen rejection and late completion passed.');
}
main().catch(error => { console.error(error); process.exitCode = 1; });
