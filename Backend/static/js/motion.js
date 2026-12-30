const studybotMotion = (() => {
  const storageKey = 'studybot.motion';
  const device = window.matchMedia('(prefers-reduced-motion: reduce)');
  const root = document.documentElement;
  let preference = 'device';
  try { preference = localStorage.getItem(storageKey) || 'device'; }
  catch { /* The setting still works for the current page. */ }

  function apply(value) {
    preference = ['reduce', 'full'].includes(value) ? value : 'device';
    root.dataset.motion = preference === 'device'
      ? (device.matches ? 'reduce' : 'full')
      : preference;
  }

  apply(preference);
  const listeners = new Set();
  function update(value) {
    apply(value);
    listeners.forEach(listener => listener(root.dataset.motion === 'reduce'));
  }

  const deviceChanged = () => {
    if (preference === 'device') update(preference);
  };
  if (device.addEventListener) device.addEventListener('change', deviceChanged);
  else device.addListener(deviceChanged);
  window.addEventListener('storage', event => {
    if (event.key === storageKey || event.key === null) update(event.newValue);
  });

  function watch(listener) {
    listeners.add(listener);
    listener(root.dataset.motion === 'reduce');
  }

  return {
    get reduced() { return root.dataset.motion === 'reduce'; },
    get preference() { return preference; },
    setPreference(value) {
      update(value);
      try { localStorage.setItem(storageKey, preference); }
      catch { /* Keep the in-page setting. */ }
    },
    watch,
    animate(draw, onChange = () => {}) {
      let frame = null;
      function tick(now) {
        draw(now);
        frame = requestAnimationFrame(tick);
      }
      watch(reduced => {
        if (frame !== null) cancelAnimationFrame(frame);
        frame = null;
        onChange(reduced);
        if (!reduced) frame = requestAnimationFrame(tick);
      });
    },
  };
})();
