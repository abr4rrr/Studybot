const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const events = {}, attributes = {}, controls = {}, storage = new Map();
const drawing = new Proxy({measureText: text => ({width: String(text).length * 11})}, {get: (target, key) => target[key] ?? (() => {})});
const screen = {
  getContext: () => drawing,
  setAttribute: (key, value) => { attributes[key] = value; },
  addEventListener: (key, fn) => { events[key] = fn; },
  getBoundingClientRect: () => ({left: 0, top: 0, width: 466, height: 466}),
  setPointerCapture: () => {},
};
let now = 1000;
const context = vm.createContext({
  document: {
    documentElement: {dataset: {}},
    getElementById: id => id === 'robot-screen' ? screen : (controls[id] ??= {addEventListener() {}}),
    addEventListener: () => {},
    querySelector: () => null, querySelectorAll: () => [],
  },
  window: {
    matchMedia: () => ({matches: false, addEventListener() {}}),
    addEventListener() {},
  },
  localStorage: {getItem: key => storage.get(key), setItem: (key, value) => storage.set(key, value)},
  requestAnimationFrame: () => 1,
  cancelAnimationFrame: () => {},
  clearInterval: () => {},
  Date: {now: () => now},
  fetch: async url => ({json: async () => url.endsWith('/timer') ? {timer: {active: false}} : []}),
  setInterval: () => {},
});
for (const filename of ['motion.js', 'app.js', 'timer-screen.js', 'robot-preview.js']) {
  vm.runInContext(fs.readFileSync(path.join(__dirname, '../../Backend/static/js', filename), 'utf8'), context);
}
const run = code => vm.runInContext(code, context);
const recording = () => run('sim.recording');
assert.match(attributes['aria-label'], /Battery: 78%/);
controls['battery-preview'].onchange({target: {value: 'usb'}});
assert.match(attributes['aria-label'], /Battery: USB/);
controls['battery-preview'].onchange({target: {value: 'unknown'}});
assert.match(attributes['aria-label'], /Battery: --%/);
run('sim.battery = {available: true, connected: true, charging: false, percent: 128}; draw()');
assert.match(attributes['aria-label'], /Battery: --%/, 'An invalid gauge value must not become a percentage.');
controls['battery-preview'].onchange({target: {value: 'normal'}});
function swipe(x1, y1, x2, y2) {
  events.pointerdown({clientX: x1, clientY: y1, pointerId: 1});
  now += 150;
  events.pointermove({clientX: x2, clientY: y2});
  events.pointerup({clientX: x2, clientY: y2});
}

controls['boot-preview'].onclick();
assert(recording());
controls['battery-preview'].onchange({target: {value: 'charging'}});
assert.match(attributes['aria-label'], /Battery: 78%. Charging/);
assert(recording(), 'Battery state updates must not stop recording.');
run('tap(233, 88)');
assert(recording(), 'The recording indicator must not stop recording.');
now += 100;
run('tap(233, 225)');
now += 100;
run('tap(233, 225)');
assert(recording(), 'Double-tap animation must not stop recording.');
run("studybotMotion.setPreference('reduce')");
assert.equal(storage.get('studybot.motion'), 'reduce');
assert.equal(run('document.documentElement.dataset.motion'), 'reduce');
assert.equal(run('sim.zapUntil'), 0, 'Reducing motion stops an ongoing zap.');
run('tap(233, 225); tap(233, 225)');
assert.equal(run('sim.zapUntil'), 0, 'Reduced motion skips the face reaction.');
assert(recording(), 'Reducing motion must not stop recording.');
swipe(233, 30, 233, 145);
assert(run('sim.controls'));
swipe(359, 365, 107, 365);
assert.equal(run('sim.brightness'), 10, 'Dragging left sets the minimum visible brightness.');
assert(run('sim.controls'), 'Brightness dragging must not open the app list.');
swipe(107, 365, 233, 365);
assert.equal(run('sim.brightness'), 55, 'Dragging adjusts brightness continuously.');
swipe(233, 365, 430, 365);
assert.equal(run('sim.brightness'), 100, 'Brightness is clamped at the slider end.');
run('tap(154, 205)');
assert(!run('sim.wifi'));
assert.match(attributes['aria-label'], /WiFi disconnected/);
now += 12000; run('draw()');
assert(!run('sim.wifi'), 'WiFi must remain off until switched on.');
assert(recording(), 'Turning WiFi off must preserve recording.');
run('tap(312, 205)');
assert.equal(run('sim.syncUntil'), 0, 'Offline Sync does not pretend to connect.');
run('tap(154, 205)');
assert.match(attributes['aria-label'], /WiFi connecting/);
now += 1600; run('draw()');
assert.match(attributes['aria-label'], /WiFi connected/);
run('tap(312, 205)');
assert(run('sim.syncUntil > Date.now()'), 'Sync shows that a refresh was requested.');
assert(recording(), 'Changing brightness must not stop recording.');
swipe(233, 330, 233, 230);
assert(!run('sim.controls'));
assert(recording(), 'Closing controls must not stop recording.');
swipe(365, 233, 210, 233);
assert.equal(run('sim.page'), 'apps');
assert(recording(), 'Opening another screen must not stop recording.');
run('tap(233, 150)');
assert.equal(run('sim.page'), 'record');
run('tap(233, 180)');
assert(recording(), 'Tapping outside the explicit Stop button must not stop recording.');
run('tap(233, 350)');
assert(!recording(), 'The explicit app Stop button must stop recording.');
controls['boot-preview'].onclick();
assert(recording());
controls['boot-preview'].onclick();
assert(!recording(), 'BOOT must still stop recording.');
console.log('Recording survives dot taps, gestures, animation, brightness, WiFi, sync and navigation; app Stop and BOOT work.');

controls['apps-preview'].onclick();
run('tap(233, 346)');
run('tap(143, 280)');
assert.equal(run('sim.minutes'), 24, 'The round minus control reduces the chosen duration.');
run('tap(323, 280)');
assert.equal(run('sim.minutes'), 25, 'The round plus control increases the chosen duration.');
run('tap(233, 365)');
assert.equal(run('sim.local.total'), 1500, 'Start uses the selected offline duration.');
controls['boot-preview'].onclick();
run('tap(233, 225)');
assert(!run('sim.timerMenu'), 'Touching the clock once leaves the menu closed.');
now += 100;
run('tap(233, 225)');
assert(run('sim.timerMenu'), 'Double tapping the clock opens the timer menu.');
assert.match(attributes['aria-label'], /Pause. Turn off/);
run('tap(233, 214)');
assert(run('sim.local.paused'), 'Choosing Pause freezes the timer.');
const paused = run('remaining(sim.local)');
now += 3000;
assert.equal(run('remaining(sim.local)'), paused, 'Paused time must not count down.');
run('tap(86, 228)');
now += 100;
run('tap(86, 228)');
assert(run('sim.timerMenu'), 'Double tapping away from the center also opens the menu.');
assert.match(attributes['aria-label'], /Resume. Turn off/);
run('tap(233, 214)');
assert(!run('sim.local.paused'), 'Resume continues from the paused time.');
now += 1000;
assert.equal(run('remaining(sim.local)'), paused - 1);
run('tap(233, 289)');
assert(run('sim.local'), 'The Turn off area does nothing until the menu opens.');
run('tap(311, 355)');
now += 100;
run('tap(311, 355)');
run('tap(233, 289)');
assert.equal(run('sim.local'), null, 'Turn off clears the offline timer.');
assert.equal(run('sim.page'), 'local');
assert(recording(), 'Timer actions must not stop recording.');
controls['boot-preview'].onclick();
assert(!recording(), 'BOOT still stops recording after a timer ends.');
console.log('Double tap controls pause, resume and turn off the timer while recording continues.');
controls['apps-preview'].onclick();
run('tap(233, 250)');
assert.equal(run('sim.page'), 'planner', 'The Reminders row opens its app.');
controls['apps-preview'].onclick();
run('tap(233, 346)');
assert.equal(run('sim.page'), 'local', 'The Offline timer row opens its app.');

run("sim.items = Array.from({length: 4}, (_, i) => ({id: i + 1, kind: i === 3 ? 'exam' : 'reminder', subject: 'Physics', title: 'Density worksheet, questions 1 to 5', date: '2026-10-17', notes: 'Show calculations and units. '.repeat(15)})); sim.page = 'planner'; draw()");
run('tap(333, 405)');
assert.equal(run('sim.listPage'), 1, 'Next reveals reminders beyond the first three.');
run('tap(233, 167)');
assert.equal(run('sim.page'), 'detail');
assert.equal(run('sim.detail.id'), 4, 'The displayed item opens the correct detail.');
run('tap(333, 405)');
assert.equal(run('sim.detailPage'), 1, 'Long reminder details remain accessible through pagination.');
console.log('Manual timer setup, reminder navigation and long-detail pagination work with the new layout.');
