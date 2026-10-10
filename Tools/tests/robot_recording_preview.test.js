const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const events = {}, attributes = {}, controls = {};
const drawing = new Proxy({}, {get: (target, key) => target[key] ?? (() => {})});
const screen = {
  getContext: () => drawing,
  setAttribute: (key, value) => { attributes[key] = value; },
  addEventListener: (key, fn) => { events[key] = fn; },
  getBoundingClientRect: () => ({left: 0, top: 0, width: 466, height: 466}),
  setPointerCapture: () => {},
};
let now = 1000;
const context = vm.createContext({
  document: {getElementById: id => id === 'robot-screen' ? screen : (controls[id] ??= {})},
  Date: {now: () => now},
  fetch: async url => ({json: async () => url.endsWith('/timer') ? {timer: {active: false}} : []}),
  setInterval: () => {},
});
vm.runInContext(fs.readFileSync(path.join(__dirname, '../../Backend/static/js/robot-preview.js'), 'utf8'), context);
const run = code => vm.runInContext(code, context);
const recording = () => run('sim.recording');
function swipe(x1, y1, x2, y2) {
  events.pointerdown({clientX: x1, clientY: y1, pointerId: 1});
  now += 150;
  events.pointermove({clientX: x2, clientY: y2});
  events.pointerup({clientX: x2, clientY: y2});
}

controls['boot-preview'].onclick();
assert(recording());
run('tap(233, 88)');
assert(recording(), 'The recording indicator must not stop recording.');
now += 100;
run('tap(233, 225)');
now += 100;
run('tap(233, 225)');
assert(recording(), 'Double-tap animation must not stop recording.');
swipe(233, 30, 233, 145);
assert(run('sim.controls'));
run('tap(122, 200)');
assert(recording(), 'Changing brightness must not stop recording.');
run('tap(341, 340)');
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
console.log('Recording survives dot taps, gestures, animation, brightness and navigation; app Stop and BOOT work.');

run("sim.local = {end: Date.now() + 60000, total: 60, paused: false}; sim.page = 'local'");
run('tap(233, 225)');
assert(!run('sim.local.paused'), 'Touching the clock must not pause the timer.');
run('tap(333, 377)');
assert(run('sim.local.paused'), 'The circular Pause button pauses the offline timer.');
const paused = run('remaining(sim.local)');
now += 3000;
assert.equal(run('remaining(sim.local)'), paused, 'A paused timer must retain its remaining time.');
run('tap(333, 377)');
assert(!run('sim.local.paused'), 'Resume restarts the offline countdown.');
run('tap(133, 377)');
assert.equal(run('sim.local'), null, 'Cancel clears the offline timer.');
assert.equal(run('sim.page'), 'local');
console.log('Circular timer controls pause, resume and cancel; clock taps leave the timer running.');
controls['apps-preview'].onclick();
run('tap(233, 250)');
assert.equal(run('sim.page'), 'planner', 'The Reminders row opens its app.');
controls['apps-preview'].onclick();
run('tap(233, 346)');
assert.equal(run('sim.page'), 'local', 'The Offline timer row opens its app.');
